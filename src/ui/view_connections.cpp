// Connections stage: mailboxes, Slack workspaces, databases and AI services.
#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "core/http.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/process.h"
#include "core/strutil.h"
#include "model/nodespec.h"
#include "services/ai_service.h"
#include "services/email_service.h"
#include "services/slack_oauth.h"
#include "services/slack_service.h"
#include "services/sql_service.h"
#include "ui/app.h"
#include "ui/theme.h"

namespace sb {
namespace {

// Connection tests hit the network, so they run on a detached thread and drop
// their result into this table for the UI to pick up.
struct TestState {
    bool running = false;
    bool ok = false;
    std::string message;
    std::string finishedAt;
};

std::mutex& testMutex() {
    static std::mutex mutex;
    return mutex;
}

std::map<std::string, TestState>& testResults() {
    static std::map<std::string, TestState> results;
    return results;
}

TestState testStateFor(const std::string& connectionId) {
    std::lock_guard<std::mutex> lock(testMutex());
    auto it = testResults().find(connectionId);
    return it == testResults().end() ? TestState{} : it->second;
}

void startTest(const Connection& connection) {
    {
        std::lock_guard<std::mutex> lock(testMutex());
        TestState& state = testResults()[connection.id];
        if (state.running) return;
        state.running = true;
        state.message = "testing...";
    }
    // A copy of the connection is captured: the user may keep editing while the
    // test is in flight.
    std::thread([connection] {
        std::string message;
        bool ok = false;
        switch (connection.kind) {
            case ServiceKind::Email: ok = EmailService::test(connection, message); break;
            case ServiceKind::Slack: ok = SlackService::test(connection, message); break;
            case ServiceKind::Sql:   ok = SqlService::test(connection, message); break;
            default:                 ok = AiService::test(connection, message); break;
        }
        SB_LOG_INFO("test", connection.name + ": " + (ok ? "ok - " : "failed - ") + message);
        std::lock_guard<std::mutex> lock(testMutex());
        TestState& state = testResults()[connection.id];
        state.running = false;
        state.ok = ok;
        state.message = message;
        state.finishedAt = clockHM();
    }).detach();
}

std::string kindHint(ServiceKind kind) {
    switch (kind) {
        case ServiceKind::Email:
            return "IMAP is used to read the mailbox, SMTP to answer. For Gmail and Outlook use an "
                   "app password, not the account password.";
        case ServiceKind::Slack:
            return "Sign in and SLA Buddy asks Slack for everything a flow needs: posting, reading "
                   "a channel and adding itself to public channels. A bot token can still be "
                   "pasted by hand instead.";
        case ServiceKind::Sql:
            return "Queries run through the database's own command line client, so whatever works "
                   "in your terminal works here.";
        case ServiceKind::ClaudeCli:
            return "Runs the `claude` command line. Non-interactive prompts use -p; the 'AI: fix it' "
                   "node can add -w to work inside a fresh git worktree.";
        case ServiceKind::CopilotCli:
            return "Runs the GitHub Copilot CLI. SLA Buddy creates the git worktree itself when a "
                   "node asks for one.";
        case ServiceKind::OpenAi:
            return "Any OpenAI-compatible endpoint works - change the base URL for Azure or a local "
                   "gateway.";
    }
    return {};
}

// A new connection named after its kind is indistinguishable from the one that
// already exists, in every dropdown that lists it.
std::string uniqueConnectionName(const Config& cfg, ServiceKind kind) {
    std::string base = serviceKindLabel(kind);
    std::string candidate = base;
    for (int n = 2;; ++n) {
        bool taken = false;
        for (const auto& conn : cfg.connections)
            if (equalsCI(conn.name, candidate)) taken = true;
        if (!taken) return candidate;
        candidate = base + " " + std::to_string(n);
    }
}

int changedAdvancedCount(const Connection& connection) {
    int changed = 0;
    for (const auto& spec : connectionParams(connection.kind)) {
        if (!spec.advanced) continue;
        if (trim(connection.param(spec.key, spec.def)) != trim(spec.def)) ++changed;
    }
    return changed;
}

void applyEmailPreset(App& app, Connection& connection, const EmailPreset& preset) {
    connection.setParam("imap_host", preset.imapHost);
    connection.setParam("imap_port", std::to_string(preset.imapPort));
    connection.setParam("smtp_host", preset.smtpHost);
    connection.setParam("smtp_port", std::to_string(preset.smtpPort));
    connection.setParam("smtp_security", preset.smtpSecurity);
    app.markDirty();
    app.setStatus(preset.name + " servers filled in: " + preset.imapHost + " for reading, " +
                  preset.smtpHost + " for sending. Your address and password were left alone.");
}

void drawEmailPresets(App& app, Connection& connection) {
    sectionHeader("Who hosts this mailbox?");
    textWrappedMuted("Pick your provider and the server settings are filled in for you. Your "
                     "address and password are never touched.");

    const std::vector<EmailPreset>& presets = emailPresets();
    const ImGuiStyle& style = ImGui::GetStyle();
    float rightEdge = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    for (size_t i = 0; i < presets.size(); ++i) {
        if (ImGui::Button(presets[i].name.c_str())) applyEmailPreset(app, connection, presets[i]);
        if (i + 1 >= presets.size()) break;
        float nextWidth = ImGui::CalcTextSize(presets[i + 1].name.c_str()).x +
                          style.FramePadding.x * 2.0f;
        if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + nextWidth < rightEdge)
            ImGui::SameLine();
    }

    const EmailPreset* current = matchingEmailPreset(connection);
    if (!current || current->appPasswordNote.empty()) return;
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
    ImGui::TextWrapped("%s", current->appPasswordNote.c_str());
    ImGui::PopStyleColor();
    // The page is two clicks deep in account settings under a name nobody
    // remembers, so the app goes there instead of printing the address.
    if (ImGui::Button("Open the app password page")) {
        if (openUrl(current->appPasswordUrl)) {
            app.setStatus(current->name + ": the app password page was opened in your browser");
        } else {
            ImGui::SetClipboardText(current->appPasswordUrl.c_str());
            app.setStatus("no browser could be started - the address was copied to the clipboard "
                          "instead",
                          true);
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("copy the address")) {
        ImGui::SetClipboardText(current->appPasswordUrl.c_str());
        app.setStatus("address copied to the clipboard");
    }
}

// ---------------------------------------------------------- Slack sign-in
// A login that finished belongs to the connection it was started from, not to
// whatever happens to be selected now - the user is free to click around while
// the browser is open.
void applyFinishedSlackLogin(App& app) {
    SlackLoginStatus finished;
    if (!takeSlackLoginResult(finished)) return;
    Connection* target = app.config().findConnection(finished.connectionId);
    if (!target) {
        SB_LOG_WARN("slack/login",
                    "the connection this login belonged to is gone - the token was dropped");
        return;
    }
    target->setParam("bot_token", finished.botToken);
    app.markDirty();
    app.setStatus(finished.teamName.empty()
                      ? "signed in to Slack - the bot token was filled in"
                      : "signed in to " + finished.teamName + " - the bot token was filled in");
    // The next question is always "does it work", so it is answered without
    // waiting to be asked.
    startTest(*target);
}

// The alternative to this panel is: create a Slack app, tick four scopes,
// install it, copy a token out of a web page. Here it is one button and one
// Allow.
void drawSlackLogin(App& app, Connection& connection) {
    SlackLoginStatus status = slackLoginStatus();
    bool mine = status.connectionId == connection.id;
    SlackAppCredentials credentials = slackAppCredentials(connection);

    sectionHeader("Signing in");

    if (!credentials.complete()) {
        textWrappedMuted("This build of SLA Buddy has no Slack app of its own registered, so it "
                         "cannot open a login for you. Paste a bot token below, or put the client "
                         "id and secret of your own Slack app into the advanced settings.");
        return;
    }

    bool busy = mine && (status.stage == SlackLoginStage::Waiting ||
                         status.stage == SlackLoginStage::Exchanging);
    if (!busy) {
        bool signedIn = !trim(connection.param("bot_token")).empty();
        if (ImGui::Button(signedIn ? "Sign in to Slack again" : "Sign in to Slack", ImVec2(200, 0))) {
            std::string error;
            if (startSlackLogin(connection, error)) app.setStatus("waiting for your browser...");
            else app.setStatus(error, true);
        }
        ImGui::SameLine();
        textWrappedMuted(signedIn ? "Replaces the token below with a fresh one."
                                  : "Opens Slack in your browser and fills in the token for you.");
        if (mine && status.stage == SlackLoginStage::Failed) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorDanger());
            ImGui::TextWrapped("%s", status.message.c_str());
            ImGui::PopStyleColor();
        }
        return;
    }

    heartbeat(colorAccent(), ImGui::GetTime());
    ImGui::SameLine();
    ImGui::TextWrapped("%s", status.message.c_str());
    if (ImGui::Button("Cancel")) {
        cancelSlackLogin();
        app.setStatus("the Slack login was cancelled");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("open the page again")) openUrl(status.authorizeUrl);
    ImGui::SameLine();
    if (ImGui::SmallButton("copy the address")) {
        ImGui::SetClipboardText(status.authorizeUrl.c_str());
        app.setStatus("the login address was copied - paste it into a browser");
    }

    // Only offered while nothing has arrived: once the browser has reached the
    // app, pasting anything by hand is a step backwards.
    if (!status.loopbackHeard && ImGui::TreeNode("The browser cannot get back to SLA Buddy?")) {
        textWrappedMuted("Slack sends the browser to an address on this machine. If the page ends "
                         "in an error, copy the whole address out of the browser and paste it "
                         "here.");
        static std::string pasted;
        ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - 110.0f));
        ImGui::InputTextWithHint("##pastedcode", "http://localhost:53682/...?code=...", &pasted);
        ImGui::SameLine();
        if (ImGui::Button("Use this")) {
            submitSlackLoginCode(pasted);
            pasted.clear();
        }
        ImGui::TreePop();
    }
}

void drawTestSection(const Connection& connection) {
    sectionHeader("Does it work?");
    TestState state = testStateFor(connection.id);
    if (state.running) ImGui::BeginDisabled();
    if (ImGui::Button("Test this connection", ImVec2(200, 0))) startTest(connection);
    if (state.running) ImGui::EndDisabled();
    ImGui::SameLine();
    if (state.running) {
        heartbeat(colorAccent(), ImGui::GetTime());
        ImGui::SameLine();
        ImGui::TextUnformatted("testing...");
    } else if (!state.finishedAt.empty()) {
        statusDot(state.ok ? colorSuccess() : colorDanger());
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, state.ok ? colorSuccess() : colorDanger());
        ImGui::TextWrapped("%s (%s)", state.message.c_str(), state.finishedAt.c_str());
        ImGui::PopStyleColor();
    } else {
        textMuted("not tested yet");
    }
}

void drawAvailabilityHint(const Connection& connection) {
    if (connection.kind == ServiceKind::Email || connection.kind == ServiceKind::Slack ||
        connection.kind == ServiceKind::OpenAi) {
        if (!curlAvailable()) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorDanger());
            ImGui::TextWrapped("curl was not found on PATH - this connection cannot work until it is "
                               "installed.");
            ImGui::PopStyleColor();
        }
        return;
    }
    std::string exe;
    if (connection.kind == ServiceKind::Sql) exe = SqlService::clientExecutable(connection);
    else exe = trim(connection.param("command"));
    if (exe.empty()) return;

    // Looking up an executable spawns a process, so cache the answer.
    static std::map<std::string, bool> cache;
    auto it = cache.find(exe);
    if (it == cache.end()) {
        cache[exe] = executableExists(exe);
        it = cache.find(exe);
    }
    if (!it->second) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
        ImGui::TextWrapped("'%s' was not found on PATH. Set the full path if it lives somewhere else.",
                           exe.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::SmallButton("check again")) cache.erase(exe);
    }
}

} // namespace

void drawConnectionsView(App& app) {
    Config& cfg = app.config();
    applyFinishedSlackLogin(app);

    ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_NoSavedSettings;
    if (!ImGui::BeginTable("##connlayout", 2, flags)) return;
    ImGui::TableSetupColumn("list", ImGuiTableColumnFlags_WidthFixed, 320.0f);
    ImGui::TableSetupColumn("editor", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableNextRow();

    // ---- list -----------------------------------------------------------
    ImGui::TableSetColumnIndex(0);
    ImGui::BeginChild("##connlist", ImVec2(0, 0));
    if (ImGui::Button("+ Connection", ImVec2(-FLT_MIN, 0))) ImGui::OpenPopup("##newconn");
    if (ImGui::BeginPopup("##newconn")) {
        for (ServiceKind kind : allServiceKinds()) {
            if (ImGui::MenuItem(serviceKindLabel(kind))) {
                Connection connection;
                connection.id = newId("conn");
                connection.kind = kind;
                connection.name = uniqueConnectionName(cfg, kind);
                for (const auto& spec : connectionParams(kind)) connection.params[spec.key] = spec.def;
                cfg.connections.push_back(connection);
                app.selectedConnectionId = connection.id;
                app.markDirty();
            }
        }
        ImGui::EndPopup();
    }

    ImGui::BeginChild("##connitems", ImVec2(0, 0), true);
    std::string toDelete;
    for (const auto& connection : cfg.connections) {
        ImGui::PushID(connection.id.c_str());
        TestState state = testStateFor(connection.id);
        ImVec4 dotColor = colorMuted();
        if (state.running) dotColor = colorAccent();
        else if (!state.finishedAt.empty()) dotColor = state.ok ? colorSuccess() : colorDanger();
        statusDot(dotColor);
        ImGui::SameLine();

        bool selected = connection.id == app.selectedConnectionId;
        if (ImGui::Selectable(connection.name.c_str(), selected))
            app.selectedConnectionId = connection.id;
        if (ImGui::BeginPopupContextItem("##connctx")) {
            if (ImGui::MenuItem("Duplicate")) {
                Connection copy = connection;
                copy.id = newId("conn");
                copy.name = connection.name + " (copy)";
                cfg.connections.push_back(copy);
                app.markDirty();
            }
            if (ImGui::MenuItem("Delete")) toDelete = connection.id;
            ImGui::EndPopup();
        }
        ImGui::SameLine(ImGui::GetContentRegionMax().x - 130.0f);
        ImGui::TextDisabled("%s", serviceKindId(connection.kind));
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::EndChild();

    if (!toDelete.empty()) {
        // Nodes referring to this connection keep the id and start warning, which
        // is better than silently rewiring them to something else.
        cfg.connections.erase(std::remove_if(cfg.connections.begin(), cfg.connections.end(),
                                             [&](const Connection& c) { return c.id == toDelete; }),
                              cfg.connections.end());
        if (app.selectedConnectionId == toDelete)
            app.selectedConnectionId = cfg.connections.empty() ? std::string()
                                                               : cfg.connections.front().id;
        app.markDirty();
    }

    // ---- editor ---------------------------------------------------------
    ImGui::TableSetColumnIndex(1);
    ImGui::BeginChild("##conneditor", ImVec2(0, 0));
    Connection* connection = cfg.findConnection(app.selectedConnectionId);
    if (!connection) {
        textWrappedMuted("Pick a connection on the left, or add a new one. Flows reference these by "
                         "name, so a mailbox can be reused by every project.");
        ImGui::EndChild();
        ImGui::EndTable();
        return;
    }

    badge(serviceKindLabel(connection->kind), colorAccent());
    ImGui::SameLine();
    ImGui::TextDisabled("id %s", connection->id.c_str());

    if (ImGui::InputText("Name##connname", &connection->name)) app.markDirty();
    textWrappedMuted(kindHint(connection->kind));
    drawAvailabilityHint(*connection);

    if (connection->kind == ServiceKind::Email) drawEmailPresets(app, *connection);
    if (connection->kind == ServiceKind::Slack) drawSlackLogin(app, *connection);

    // The one question everybody has about a connection, so it is answered
    // before the fields instead of below them.
    drawTestSection(*connection);

    const std::vector<ParamSpec>& specs = connectionParams(connection->kind);
    sectionHeader("Settings");
    ImGui::PushItemWidth(std::min(520.0f, ImGui::GetContentRegionAvail().x * 0.7f));
    for (const auto& spec : specs) {
        if (spec.advanced) continue;
        if (drawParamEditor(app, spec, connection->params, connection->id + "_", connection->id)) app.markDirty();
    }
    ImGui::PopItemWidth();

    bool hasAdvanced = false;
    for (const auto& spec : specs) hasAdvanced = hasAdvanced || spec.advanced;
    if (hasAdvanced) {
        // Nothing may hide silently, so a changed field is announced on the
        // closed header. The ### keeps the id stable while the count changes.
        int changed = changedAdvancedCount(*connection);
        std::string header = "Advanced settings";
        if (changed > 0) header += " (" + std::to_string(changed) + " changed)";
        header += "###advanced";
        if (ImGui::CollapsingHeader(header.c_str())) {
            textWrappedMuted("Ports, folders and the rest. The defaults are right for almost "
                             "every provider.");
            ImGui::PushItemWidth(std::min(520.0f, ImGui::GetContentRegionAvail().x * 0.7f));
            for (const auto& spec : specs) {
                if (!spec.advanced) continue;
                if (drawParamEditor(app, spec, connection->params, connection->id + "_", connection->id))
                    app.markDirty();
            }
            ImGui::PopItemWidth();
        }
    }

    if (connection->kind == ServiceKind::ClaudeCli || connection->kind == ServiceKind::CopilotCli) {
        sectionHeader("Agent mode");
        textWrappedMuted(
            AiService::supportsNativeWorktree(*connection)
                ? "This CLI creates the git worktree itself when a node asks for one - the worktree "
                  "flag from the advanced settings is passed straight through."
                : "SLA Buddy will run `git worktree add` on the node's working directory and start "
                  "the agent there, so your checkout stays untouched. The branch is kept for review.");

        sectionHeader("Taking a session over");
        textWrappedMuted(
            "Opens the CLI in a window of its own instead of running it to the end and reading "
            "the answer, so the session can be watched and driven by hand - or, with the remote "
            "control flags above, from the Claude app while you are somewhere else. The "
            "'AI: fix it' node does the same for every run once 'Open it as a session I can "
            "take over' is ticked on it.");

        // Remembered per connection: two CLIs usually belong to two checkouts.
        static std::map<std::string, std::string> sessionFolders;
        std::string& folder = sessionFolders[connection->id];
        if (folder.empty()) folder = envOr("USERPROFILE", envOr("HOME", std::string()));

        ImGui::SetNextItemWidth(std::max(160.0f, ImGui::GetContentRegionAvail().x - 220.0f));
        ImGui::InputTextWithHint("##sessionfolder", "folder to start in", &folder);
        ImGui::SameLine();
        if (ImGui::Button("Open a session now", ImVec2(190, 0))) {
            AiRequest req;
            req.agentMode = true;
            req.allowWrite = true;
            req.workingDir = trim(folder);
            AiResponse opened;
            if (AiService::startInteractive(*connection, req, opened))
                app.setStatus("session opened in its own window: " + opened.commandLine);
            else
                app.setStatus(opened.error, true);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Starts %s here and hands the window to you.",
                              trim(connection->param("command")).c_str());
    }

    ImGui::EndChild();
    ImGui::EndTable();
}

} // namespace sb
