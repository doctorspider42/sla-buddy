#include "services/slack_service.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>

#include <json.hpp>

#include "core/http.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/strutil.h"

using nlohmann::json;

namespace sb {
namespace {

constexpr const char* kSrc = "slack";

struct SlackCall {
    bool ok = false;
    json payload;
    std::string error;      // ready for a banner
    std::string apiError;   // the bare Slack code, e.g. "not_in_channel"
};

SlackCall call(const Connection& conn, const std::string& method, const json& body,
               const std::string& query = {}) {
    SlackCall result;
    std::string token = resolveSecret(conn.param("bot_token"));
    if (trim(token).empty()) {
        result.error = "the Slack connection has no bot token (xoxb-...) configured";
        return result;
    }

    HttpRequest req;
    req.method = body.is_null() ? "GET" : "POST";
    req.url = conn.param("api_base", "https://slack.com/api") + "/" + method;
    if (!query.empty()) req.url += "?" + query;
    req.headers = {"Authorization: Bearer " + token, "Content-Type: application/json; charset=utf-8"};
    if (!body.is_null()) req.body = body.dump();
    req.timeoutMs = 30000;

    HttpResponse res = httpRequest(req);
    if (!res.ok()) {
        result.error = "Slack " + method + " failed: " + res.failureReason();
        return result;
    }
    try {
        result.payload = json::parse(res.body);
    } catch (const std::exception& e) {
        result.error = std::string("Slack returned a non-JSON reply: ") + e.what();
        return result;
    }
    if (!result.payload.value("ok", false)) {
        std::string apiError = result.payload.value("error", "unknown_error");
        result.apiError = apiError;
        result.error = "Slack rejected the call: " + apiError;
        if (apiError == "not_in_channel")
            result.error += " - the bot is not in that channel and could not add itself; invite it, "
                            "or sign in again so it may join channels on its own";
        else if (apiError == "channel_not_found")
            result.error += " - check the channel name or id";
        else if (apiError == "invalid_auth" || apiError == "not_authed")
            result.error += " - the bot token is wrong or expired";
        else if (apiError == "missing_scope") {
            std::string needed = result.payload.value("needed", std::string());
            result.error += needed.empty()
                                ? " - the bot token is missing a permission scope"
                                : " - add the '" + needed +
                                      "' scope to the Slack app and install it again";
        }
        return result;
    }
    result.ok = true;
    return result;
}

// Slack timestamps are "<10 digit epoch>.<6 digits>", so a plain string compare
// orders them correctly for the next few centuries.
bool tsNewer(const std::string& a, const std::string& b) { return a > b; }

bool looksLikeChannelId(const std::string& s) {
    if (s.size() < 9 || (s[0] != 'C' && s[0] != 'G' && s[0] != 'D')) return false;
    for (char c : s)
        if (!isupper((unsigned char)c) && !isdigit((unsigned char)c)) return false;
    return true;
}

std::mutex& cacheMutex() {
    static std::mutex mutex;
    return mutex;
}

// connection id + lower case channel name -> (channel id, canonical name)
std::map<std::string, std::pair<std::string, std::string>>& channelCache() {
    static std::map<std::string, std::pair<std::string, std::string>> cache;
    return cache;
}

// connection id + user id -> display name
std::map<std::string, std::string>& userCache() {
    static std::map<std::string, std::string> cache;
    return cache;
}

// One walk through conversations.list, filling the name cache on the way. The
// list is paged; 20 pages is 4000 channels, past which a picker is the wrong
// interface anyway.
bool loadChannels(const Connection& conn, std::vector<SlackChannel>& out, std::string& error) {
    std::string cursor;
    for (int page = 0; page < 20; ++page) {
        std::string query = "types=public_channel,private_channel&exclude_archived=true&limit=200";
        if (!cursor.empty()) query += "&cursor=" + urlEncode(cursor);
        SlackCall res = call(conn, "conversations.list", json(), query);
        if (!res.ok) {
            error = res.error;
            return false;
        }
        for (const auto& item : res.payload.value("channels", json::array())) {
            SlackChannel channel;
            channel.id = item.value("id", std::string());
            channel.name = item.value("name", std::string());
            channel.isPrivate = item.value("is_private", false);
            channel.isMember = item.value("is_member", false);
            if (channel.id.empty() || channel.name.empty()) continue;
            {
                std::lock_guard<std::mutex> lock(cacheMutex());
                channelCache()[conn.id + "|" + toLower(channel.name)] = {channel.id, channel.name};
            }
            out.push_back(channel);
        }
        cursor = res.payload.value("response_metadata", json::object())
                     .value("next_cursor", std::string());
        if (cursor.empty()) break;
    }
    return true;
}

std::string userName(const Connection& conn, const std::string& userId) {
    if (trim(userId).empty()) return {};
    std::string key = conn.id + "|" + userId;
    {
        std::lock_guard<std::mutex> lock(cacheMutex());
        auto it = userCache().find(key);
        if (it != userCache().end()) return it->second;
    }
    // users:read is optional: without it the id is still a usable variable.
    SlackCall res = call(conn, "users.info", json(), "user=" + urlEncode(userId));
    std::string name = userId;
    if (res.ok && res.payload.contains("user")) {
        const json& user = res.payload["user"];
        const json& profile = user.value("profile", json::object());
        for (const char* field : {"display_name", "real_name"}) {
            std::string candidate = profile.value(field, std::string());
            if (!trim(candidate).empty()) {
                name = candidate;
                break;
            }
        }
        if (name == userId) name = user.value("name", userId);
    } else if (!res.ok) {
        SB_LOG_DEBUG(kSrc, "could not resolve " + userId + ": " + res.error);
    }
    std::lock_guard<std::mutex> lock(cacheMutex());
    userCache()[key] = name;
    return name;
}

std::string permalinkFor(const Connection& conn, const std::string& channelId,
                         const std::string& ts) {
    SlackCall res = call(conn, "chat.getPermalink", json(),
                         "channel=" + urlEncode(channelId) + "&message_ts=" + urlEncode(ts));
    return res.ok ? res.payload.value("permalink", std::string()) : std::string();
}

} // namespace

bool SlackService::post(const Connection& conn, const std::string& channel, const std::string& text,
                        const std::string& threadTs, std::string& error, std::string* postedTs,
                        std::string* postedChannelId) {
    std::string target = trim(channel);
    if (target.empty()) target = trim(conn.param("default_channel"));
    if (target.empty()) {
        error = "no Slack channel given and the connection has no default channel";
        return false;
    }
    json body;
    body["channel"] = target;
    body["text"] = text;
    body["mrkdwn"] = true;
    if (!trim(threadTs).empty()) body["thread_ts"] = trim(threadTs);

    SlackCall res = call(conn, "chat.postMessage", body);
    if (!res.ok && res.apiError == "not_in_channel" && conn.paramBool("auto_join", true)) {
        // An app installed through the login button may add itself to a public
        // channel, so the user is not sent off to Slack to invite a bot.
        std::string joinError;
        if (joinChannel(conn, target, joinError)) res = call(conn, "chat.postMessage", body);
        else SB_LOG_DEBUG(kSrc, "could not join " + target + ": " + joinError);
    }
    if (!res.ok) {
        error = res.error;
        return false;
    }
    if (postedTs) *postedTs = res.payload.value("ts", std::string());
    if (postedChannelId) *postedChannelId = res.payload.value("channel", std::string());
    return true;
}

bool SlackService::react(const Connection& conn, const std::string& channel, const std::string& ts,
                        const std::string& emoji, std::string& error) {
    if (trim(ts).empty()) {
        error = "no message timestamp - a reaction needs the message it belongs to";
        return false;
    }
    std::string name = trim(emoji);
    // Slack wants the bare name; the colons people copy out of Slack are not part
    // of it, and neither is the skin tone suffix a picker adds.
    while (!name.empty() && name.front() == ':') name.erase(name.begin());
    while (!name.empty() && name.back() == ':') name.pop_back();
    if (name.empty()) {
        error = "no emoji name given";
        return false;
    }

    std::string channelId, channelName;
    if (!resolveChannel(conn, channel, channelId, channelName, error)) return false;

    json body;
    body["channel"] = channelId;
    body["timestamp"] = trim(ts);
    body["name"] = name;
    SlackCall res = call(conn, "reactions.add", body);
    // The same reaction twice is the flow having run twice, not a failure worth
    // stopping a run over.
    if (!res.ok && res.apiError == "already_reacted") return true;
    if (!res.ok) {
        error = res.error;
        return false;
    }
    return true;
}

bool SlackService::update(const Connection& conn, const std::string& channel, const std::string& ts,
                         const std::string& text, std::string& error) {
    if (trim(ts).empty()) {
        error = "no message timestamp - there is nothing to edit";
        return false;
    }
    std::string channelId, channelName;
    if (!resolveChannel(conn, channel, channelId, channelName, error)) return false;

    json body;
    body["channel"] = channelId;
    body["ts"] = trim(ts);
    body["text"] = text;
    SlackCall res = call(conn, "chat.update", body);
    if (!res.ok) {
        error = res.error;
        return false;
    }
    return true;
}

bool SlackService::resolveChannel(const Connection& conn, const std::string& channel,
                                  std::string& idOut, std::string& nameOut, std::string& error) {
    std::string target = trim(channel);
    if (target.empty()) target = trim(conn.param("default_channel"));
    if (target.empty()) {
        error = "no channel is set on the trigger and the connection has no default channel";
        return false;
    }
    if (target[0] == '#') target = target.substr(1);
    if (looksLikeChannelId(target)) {
        idOut = target;
        nameOut = target;
        return true;
    }

    std::string key = conn.id + "|" + toLower(target);
    {
        std::lock_guard<std::mutex> lock(cacheMutex());
        auto it = channelCache().find(key);
        if (it != channelCache().end()) {
            idOut = it->second.first;
            nameOut = it->second.second;
            return true;
        }
    }

    // conversations.list is the only way from a name to an id. The answer is
    // cached, so this runs once per channel per session.
    std::vector<SlackChannel> channels;
    if (!loadChannels(conn, channels, error)) return false;
    {
        std::lock_guard<std::mutex> lock(cacheMutex());
        auto it = channelCache().find(key);
        if (it != channelCache().end()) {
            idOut = it->second.first;
            nameOut = it->second.second;
            return true;
        }
    }

    error = "this workspace has no channel called #" + target +
            " that the bot can see - pick it from the list, or paste the channel id (C...) instead";
    return false;
}

bool SlackService::listChannels(const Connection& conn, std::vector<SlackChannel>& out,
                                std::string& error) {
    std::vector<SlackChannel> channels;
    if (!loadChannels(conn, channels, error)) return false;
    std::sort(channels.begin(), channels.end(),
              [](const SlackChannel& a, const SlackChannel& b) { return toLower(a.name) < toLower(b.name); });
    out = std::move(channels);
    return true;
}

bool SlackService::joinChannel(const Connection& conn, const std::string& channel,
                               std::string& error) {
    std::string id, name;
    if (!resolveChannel(conn, channel, id, name, error)) return false;
    json body;
    body["channel"] = id;
    SlackCall res = call(conn, "conversations.join", body);
    if (!res.ok) {
        error = res.error;
        return false;
    }
    SB_LOG_INFO(kSrc, "joined #" + name);
    return true;
}

SlackFetchResult SlackService::fetch(const Connection& conn, const std::string& channel,
                                     const std::string& sinceTs, int maxMessages, bool ignoreBots) {
    SlackFetchResult out;
    if (!resolveChannel(conn, channel, out.channelId, out.channelName, out.error)) return out;

    std::string since = trim(sinceTs);
    int limit = std::min(100, std::max(1, maxMessages));
    std::string query = "channel=" + urlEncode(out.channelId) + "&limit=" + std::to_string(limit);
    if (!since.empty()) query += "&oldest=" + urlEncode(since);

    SlackCall res = call(conn, "conversations.history", json(), query);
    if (!res.ok && res.apiError == "not_in_channel" && conn.paramBool("auto_join", true)) {
        std::string joinError;
        if (joinChannel(conn, out.channelId, joinError))
            res = call(conn, "conversations.history", json(), query);
        else
            SB_LOG_DEBUG(kSrc, "could not join " + out.channelName + ": " + joinError);
    }
    if (!res.ok) {
        out.error = res.error;
        return out;
    }
    const json& messages = res.payload.value("messages", json::array());
    if (!messages.is_array()) {
        out.error = "Slack answered without a message list";
        return out;
    }

    // Slack returns newest first; the flow should see them in the order they
    // were written.
    for (auto it = messages.rbegin(); it != messages.rend(); ++it) {
        const json& m = *it;
        std::string ts = m.value("ts", std::string());
        if (ts.empty()) continue;
        // The cursor moves over everything, including what is filtered out, so
        // a chatty join message cannot make the trigger loop.
        if (out.newestTs.empty() || tsNewer(ts, out.newestTs)) out.newestTs = ts;
        if (!since.empty() && !tsNewer(ts, since)) continue;

        std::string subtype = m.value("subtype", std::string());
        bool bot = m.contains("bot_id") || subtype == "bot_message";
        // Joins, leaves, topic changes and file comments are not requests.
        if (!subtype.empty() && subtype != "bot_message" && subtype != "thread_broadcast") {
            ++out.skipped;
            continue;
        }
        if (bot && ignoreBots) {
            ++out.skipped;
            continue;
        }

        SlackMessage msg;
        msg.ts = ts;
        msg.threadTs = m.value("thread_ts", ts);
        msg.text = m.value("text", std::string());
        msg.user = m.value("user", std::string());
        msg.fromBot = bot;
        msg.userName = bot ? m.value("username", std::string("a bot")) : userName(conn, msg.user);
        if (msg.userName.empty()) msg.userName = msg.user;
        msg.permalink = permalinkFor(conn, out.channelId, ts);
        out.messages.push_back(std::move(msg));
    }
    out.ok = true;
    return out;
}

bool SlackService::test(const Connection& conn, std::string& message) {
    SlackCall res = call(conn, "auth.test", json());
    if (!res.ok) {
        message = res.error;
        return false;
    }
    message = "connected as " + res.payload.value("user", std::string("?")) + " in workspace " +
              res.payload.value("team", std::string("?"));
    return true;
}

} // namespace sb
