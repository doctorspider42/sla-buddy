#pragma once
#include <string>

#include "model/model.h"

namespace sb {

// Identifies SLA Buddy itself to Slack - not the user, and not the workspace.
// Baked in at build time with -DSLACK_CLIENT_ID / -DSLACK_CLIENT_SECRET; a
// workspace that would rather run its own Slack app can override both on the
// connection.
struct SlackAppCredentials {
    std::string clientId;
    std::string clientSecret;
    std::string redirectUri;
    int port = 0;                 // taken from redirectUri
    bool complete() const { return !clientId.empty() && !clientSecret.empty() && port > 0; }
};
SlackAppCredentials slackAppCredentials(const Connection& conn);

// Every scope a flow can need, asked for in one go: sending the user through
// the browser a second time to add one is the friction this whole thing exists
// to remove.
std::string slackRequestedScopes();

enum class SlackLoginStage { Idle, Waiting, Exchanging, Done, Failed };

struct SlackLoginStatus {
    SlackLoginStage stage = SlackLoginStage::Idle;
    std::string connectionId;
    std::string message;
    std::string authorizeUrl;    // shown so it can be copied when no browser opened
    std::string botToken;        // Done
    std::string teamName;        // Done
    std::string grantedScopes;   // Done - what Slack actually handed over
    bool loopbackHeard = false;  // the browser reached us, so the address is right
};

// Opens the browser and starts listening for the redirect. Only one login can
// be in flight at a time. False means it never got as far as the browser.
bool startSlackLogin(const Connection& conn, std::string& error);
void cancelSlackLogin();
SlackLoginStatus slackLoginStatus();

// Hands a finished login over exactly once - the caller writes the token into
// the connection and the state goes back to Idle.
bool takeSlackLoginResult(SlackLoginStatus& out);

// Way out for a machine where the browser cannot reach the loopback address:
// the user pastes the address Slack redirected to (or just the code out of it).
void submitSlackLoginCode(const std::string& pastedUrlOrCode);

} // namespace sb
