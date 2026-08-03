#pragma once
#include <string>
#include <vector>

#include "model/model.h"

namespace sb {

struct SlackMessage {
    std::string ts;          // "1712345678.000200" - also the message id
    std::string threadTs;    // parent message when this one lives in a thread
    std::string text;
    std::string user;        // U0123...
    std::string userName;    // display name, falls back to the id
    std::string permalink;
    bool fromBot = false;
};

struct SlackFetchResult {
    bool ok = false;
    std::string error;
    std::string channelId;
    std::string channelName;
    std::vector<SlackMessage> messages;   // oldest first
    std::string newestTs;                 // cursor to remember, ignores filtering
    int skipped = 0;                      // bot posts, joins, topic changes, ...
};

struct SlackChannel {
    std::string id;
    std::string name;
    bool isPrivate = false;
    bool isMember = false;
};

class SlackService {
public:
    // Every channel the bot can see, so a channel can be picked from a list
    // instead of typed from memory. Needs channels:read, plus groups:read for
    // the private ones. Sorted by name.
    static bool listChannels(const Connection& conn, std::vector<SlackChannel>& out,
                             std::string& error);

    // Adds the bot to a public channel (conversations.join, needs channels:join).
    // This is what turns "invite the bot first" from an instruction for the user
    // into something the app does on its own.
    static bool joinChannel(const Connection& conn, const std::string& channel,
                            std::string& error);

    // Posts through chat.postMessage. `channel` may be "#name", a channel id or
    // a user id; empty falls back to the connection default. A non-empty
    // `threadTs` answers inside that thread instead of the channel. When
    // `postedTs` is given it receives the timestamp of the new message, which is
    // what a later node needs to react to it or edit it.
    static bool post(const Connection& conn, const std::string& channel, const std::string& text,
                     const std::string& threadTs, std::string& error,
                     std::string* postedTs = nullptr, std::string* postedChannelId = nullptr);

    // reactions.add - the cheapest possible "seen it" on a message, and the
    // conventional way for a bot to acknowledge a request in a busy channel.
    // Needs the reactions:write scope.
    static bool react(const Connection& conn, const std::string& channel, const std::string& ts,
                      const std::string& emoji, std::string& error);

    // chat.update - rewrites a message the bot posted earlier, so a flow can
    // replace "working on it" with the answer instead of adding a second post.
    static bool update(const Connection& conn, const std::string& channel, const std::string& ts,
                       const std::string& text, std::string& error);

    // Reads a channel through conversations.history. Messages newer than
    // `sinceTs` are returned oldest first; an empty `sinceTs` returns the newest
    // `maxMessages` messages, which is how a trigger finds its starting point.
    // Thread replies are not included - only messages posted in the channel.
    static SlackFetchResult fetch(const Connection& conn, const std::string& channel,
                                  const std::string& sinceTs, int maxMessages, bool ignoreBots);

    // "#name" / "name" / "C0123..." -> channel id. Names are looked up once and
    // then cached, so polling costs one API call.
    static bool resolveChannel(const Connection& conn, const std::string& channel,
                               std::string& idOut, std::string& nameOut, std::string& error);

    // auth.test - confirms the bot token and reports the workspace name.
    static bool test(const Connection& conn, std::string& message);
};

} // namespace sb
