#include "services/slack_oauth.h"

#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

#include <json.hpp>

#include "core/http.h"
#include "core/log.h"
#include "core/loopback.h"
#include "core/paths.h"
#include "core/strutil.h"

using nlohmann::json;

namespace sb {
namespace {

constexpr const char* kSrc = "slack/login";
constexpr int kLoginTimeoutMs = 5 * 60 * 1000;

// Build-time identity of the Slack app. Without it the button explains what is
// missing instead of opening a browser that would only show an error page.
#if defined(SLACK_CLIENT_ID)
constexpr const char* kBuiltInClientId = SLACK_CLIENT_ID;
#else
constexpr const char* kBuiltInClientId = "";
#endif
#if defined(SLACK_CLIENT_SECRET)
constexpr const char* kBuiltInClientSecret = SLACK_CLIENT_SECRET;
#else
constexpr const char* kBuiltInClientSecret = "";
#endif

struct LoginState {
    SlackLoginStatus status;
    std::string expectedState;
    std::string manualCode;
    std::shared_ptr<LoopbackServer> server;
    bool running = false;
};

std::mutex& stateMutex() {
    static std::mutex mutex;
    return mutex;
}

LoginState& state() {
    static LoginState state;
    return state;
}

// The page the browser is left on. It is the last thing the user sees of the
// login, so it says where to go back to instead of showing a blank tab.
std::string donePage() {
    return "<!doctype html><html><head><meta charset=\"utf-8\">"
           "<title>SLA Buddy</title></head>"
           "<body style=\"font-family:system-ui,sans-serif;background:#14161a;color:#e6e8ea;"
           "display:flex;align-items:center;justify-content:center;height:100vh;margin:0\">"
           "<div style=\"text-align:center;max-width:26rem\">"
           "<h1 style=\"font-size:1.4rem;font-weight:600\">You can close this tab</h1>"
           "<p style=\"color:#9aa3ad;line-height:1.5\">Slack has answered. Go back to the SLA "
           "Buddy window - the result is on the connection screen.</p>"
           "</div></body></html>";
}

int portOf(const std::string& url) {
    // http://localhost:53682/slack/callback -> 53682
    size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) return 0;
    size_t hostStart = schemeEnd + 3;
    size_t colon = url.find(':', hostStart);
    if (colon == std::string::npos) return 0;
    size_t end = url.find_first_not_of("0123456789", colon + 1);
    std::string digits = url.substr(colon + 1, end == std::string::npos ? std::string::npos
                                                                        : end - colon - 1);
    return digits.empty() ? 0 : atoi(digits.c_str());
}

void finish(SlackLoginStage stage, const std::string& message) {
    std::lock_guard<std::mutex> lock(stateMutex());
    state().status.stage = stage;
    state().status.message = message;
    state().running = false;
    if (state().server) state().server->close();
}

// code -> bot token. Slack wants the redirect address again here, and checks it
// against the one the code was issued for.
bool exchangeCode(const Connection& conn, const SlackAppCredentials& app, const std::string& code,
                  SlackLoginStatus& out, std::string& error) {
    HttpRequest req;
    req.method = "POST";
    req.url = conn.param("api_base", "https://slack.com/api") + "/oauth.v2.access";
    req.headers = {"Content-Type: application/x-www-form-urlencoded"};
    req.body = "code=" + urlEncode(code) + "&client_id=" + urlEncode(app.clientId) +
               "&client_secret=" + urlEncode(app.clientSecret) + "&redirect_uri=" +
               urlEncode(app.redirectUri);
    req.timeoutMs = 30000;

    HttpResponse res = httpRequest(req);
    if (!res.ok()) {
        error = "Slack could not be reached to finish the login: " + res.failureReason();
        return false;
    }
    json payload;
    try {
        payload = json::parse(res.body);
    } catch (const std::exception& e) {
        error = std::string("Slack answered the login with something that is not JSON: ") + e.what();
        return false;
    }
    if (!payload.value("ok", false)) {
        std::string apiError = payload.value("error", "unknown_error");
        error = "Slack refused the login: " + apiError;
        if (apiError == "invalid_code") error += " - the login took too long, try again";
        else if (apiError == "bad_redirect_uri" || apiError == "invalid_redirect_uri")
            error += " - the redirect address is not the one registered on the Slack app";
        else if (apiError == "invalid_client_id" || apiError == "bad_client_secret")
            error += " - this build of SLA Buddy carries the wrong Slack app credentials";
        return false;
    }

    out.botToken = payload.value("access_token", std::string());
    out.grantedScopes = payload.value("scope", std::string());
    out.teamName = payload.value("team", json::object()).value("name", std::string());
    if (trim(out.botToken).empty()) {
        error = "Slack finished the login without handing over a bot token";
        return false;
    }
    return true;
}

void runLogin(Connection conn, SlackAppCredentials app, std::string expectedState,
              std::shared_ptr<LoopbackServer> server, std::string authorizeUrl) {
    if (!openUrl(authorizeUrl)) {
        SB_LOG_WARN(kSrc, "no browser could be started - the address has to be opened by hand");
    }

    std::string code;
    int waited = 0;
    while (waited < kLoginTimeoutMs) {
        {
            std::lock_guard<std::mutex> lock(stateMutex());
            if (!state().running) return;   // cancelled
            if (!state().manualCode.empty()) {
                code = state().manualCode;
                state().manualCode.clear();
            }
        }
        if (!code.empty()) break;

        LoopbackRequest request;
        if (!server->waitForRequest(500, request, donePage())) {
            waited += 500;
            continue;
        }
        // A browser also asks for /favicon.ico; only the redirect carries the
        // answer, everything else is served and ignored.
        if (!request.query.count("code") && !request.query.count("error")) continue;

        {
            std::lock_guard<std::mutex> lock(stateMutex());
            state().status.loopbackHeard = true;
        }
        if (request.query.count("error")) {
            std::string reason = request.query["error"];
            finish(SlackLoginStage::Failed,
                   reason == "access_denied"
                       ? "the login was cancelled in the browser - nothing was changed"
                       : "Slack sent back an error: " + reason);
            return;
        }
        if (request.query["state"] != expectedState) {
            finish(SlackLoginStage::Failed,
                   "the answer from the browser did not belong to this login - it was ignored");
            return;
        }
        code = request.query["code"];
        break;
    }

    if (code.empty()) {
        finish(SlackLoginStage::Failed,
               "no answer came back from the browser within five minutes - start the login again");
        return;
    }

    {
        std::lock_guard<std::mutex> lock(stateMutex());
        if (!state().running) return;
        state().status.stage = SlackLoginStage::Exchanging;
        state().status.message = "finishing the login with Slack...";
    }

    SlackLoginStatus result;
    std::string error;
    if (!exchangeCode(conn, app, code, result, error)) {
        SB_LOG_WARN(kSrc, error);
        finish(SlackLoginStage::Failed, error);
        return;
    }

    SB_LOG_INFO(kSrc, "signed in to workspace " +
                          (result.teamName.empty() ? std::string("?") : result.teamName));
    std::lock_guard<std::mutex> lock(stateMutex());
    state().status.stage = SlackLoginStage::Done;
    state().status.botToken = result.botToken;
    state().status.teamName = result.teamName;
    state().status.grantedScopes = result.grantedScopes;
    state().status.message = result.teamName.empty()
                                 ? "signed in"
                                 : "signed in to " + result.teamName;
    state().running = false;
    if (state().server) state().server->close();
}

} // namespace

SlackAppCredentials slackAppCredentials(const Connection& conn) {
    SlackAppCredentials app;
    app.clientId = trim(resolveSecret(conn.param("oauth_client_id", kBuiltInClientId)));
    app.clientSecret = trim(resolveSecret(conn.param("oauth_client_secret", kBuiltInClientSecret)));
    if (app.clientId.empty()) app.clientId = trim(envOr("SLACK_CLIENT_ID", kBuiltInClientId));
    if (app.clientSecret.empty())
        app.clientSecret = trim(envOr("SLACK_CLIENT_SECRET", kBuiltInClientSecret));
    app.redirectUri = trim(conn.param("oauth_redirect", "http://localhost:53682/slack/callback"));
    // Normally the port is simply the one in the redirect address. It can be
    // set apart for a workspace whose Slack app redirects through a page of its
    // own, which then forwards to this machine.
    app.port = conn.paramInt("oauth_local_port", 0);
    if (app.port <= 0) app.port = portOf(app.redirectUri);
    return app;
}

std::string slackRequestedScopes() {
    // chat:write.public and channels:join are what let the app post to and read
    // a public channel without anybody having to invite the bot first.
    return "chat:write,chat:write.public,channels:join,channels:history,channels:read,"
           "groups:history,groups:read,users:read";
}

bool startSlackLogin(const Connection& conn, std::string& error) {
    SlackAppCredentials app = slackAppCredentials(conn);
    if (!app.complete()) {
        error = app.port > 0
                    ? "this build of SLA Buddy has no Slack app registered, so it cannot open a "
                      "login - paste a bot token instead, or fill the OAuth fields under Advanced"
                    : "the redirect address needs a port, e.g. http://localhost:53682/slack/callback";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex());
        if (state().running) {
            error = "a Slack login is already waiting for the browser";
            return false;
        }
    }

    auto server = std::make_shared<LoopbackServer>();
    if (!server->listenOn(app.port, error)) {
        error = "the login cannot start: " + error;
        return false;
    }

    std::string expected = newId("state");
    std::string authorizeUrl = "https://slack.com/oauth/v2/authorize?client_id=" +
                               urlEncode(app.clientId) + "&scope=" +
                               urlEncode(slackRequestedScopes()) + "&redirect_uri=" +
                               urlEncode(app.redirectUri) + "&state=" + urlEncode(expected);

    {
        std::lock_guard<std::mutex> lock(stateMutex());
        state() = LoginState{};
        state().running = true;
        state().expectedState = expected;
        state().server = server;
        state().status.stage = SlackLoginStage::Waiting;
        state().status.connectionId = conn.id;
        state().status.authorizeUrl = authorizeUrl;
        state().status.message = "waiting for the browser - approve SLA Buddy in your workspace";
    }

    SB_LOG_INFO(kSrc, "waiting for the Slack redirect on " + app.redirectUri);
    std::thread(runLogin, conn, app, expected, server, authorizeUrl).detach();
    return true;
}

void cancelSlackLogin() {
    std::lock_guard<std::mutex> lock(stateMutex());
    if (!state().running) return;
    state().running = false;
    state().status.stage = SlackLoginStage::Idle;
    state().status.message.clear();
    if (state().server) {
        state().server->stop();
        state().server->close();
    }
}

SlackLoginStatus slackLoginStatus() {
    std::lock_guard<std::mutex> lock(stateMutex());
    return state().status;
}

bool takeSlackLoginResult(SlackLoginStatus& out) {
    std::lock_guard<std::mutex> lock(stateMutex());
    if (state().status.stage != SlackLoginStage::Done) return false;
    out = state().status;
    state().status = SlackLoginStatus{};
    return true;
}

void submitSlackLoginCode(const std::string& pastedUrlOrCode) {
    std::string text = trim(pastedUrlOrCode);
    if (text.empty()) return;
    // Whatever the browser was left showing: the whole address, or the code cut
    // out of it.
    size_t mark = text.find("code=");
    if (mark != std::string::npos) {
        text = text.substr(mark + 5);
        size_t end = text.find('&');
        if (end != std::string::npos) text = text.substr(0, end);
        text = urlDecode(text);
    }
    std::lock_guard<std::mutex> lock(stateMutex());
    if (!state().running) return;
    state().manualCode = text;
}

} // namespace sb
