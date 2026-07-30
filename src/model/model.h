#pragma once
#include <map>
#include <string>
#include <vector>

namespace sb {

// --------------------------------------------------------------- connections
enum class ServiceKind {
    Email,        // IMAP in / SMTP out
    Slack,        // Slack Web API bot token
    Sql,          // sqlite / postgres / mysql / mssql through their CLI client
    ClaudeCli,    // `claude` command line
    CopilotCli,   // `copilot` command line (GitHub Copilot CLI)
    OpenAi,       // OpenAI-compatible HTTP API
};

const char* serviceKindId(ServiceKind kind);          // "email", "slack", ...
const char* serviceKindLabel(ServiceKind kind);       // "E-mail (IMAP/SMTP)"
bool parseServiceKind(const std::string& id, ServiceKind& out);
std::vector<ServiceKind> allServiceKinds();
bool isAiService(ServiceKind kind);

struct Connection {
    std::string id;
    std::string name;
    ServiceKind kind = ServiceKind::Email;
    std::map<std::string, std::string> params;

    std::string param(const std::string& key, const std::string& def = {}) const;
    int paramInt(const std::string& key, int def) const;
    bool paramBool(const std::string& key, bool def) const;
    void setParam(const std::string& key, const std::string& value) { params[key] = value; }
};

// ---------------------------------------------------------------- flow graph
struct FlowNode {
    int id = 0;
    std::string type;                              // node spec id, e.g. "trigger.email"
    std::string title;                              // user-visible label
    std::map<std::string, std::string> params;
    std::vector<std::string> choices;               // ai.choice outputs
    float x = 0.0f, y = 0.0f;
    bool positionApplied = false;                    // runtime flag for imnodes

    std::string param(const std::string& key, const std::string& def = {}) const;
    int paramInt(const std::string& key, int def) const;
    bool paramBool(const std::string& key, bool def) const;
};

struct FlowLink {
    int id = 0;
    int fromNode = 0;
    int fromPin = 0;      // output index on fromNode
    int toNode = 0;
    int toPin = 0;        // input index on toNode
};

struct Flow {
    std::string id;
    std::string name = "New workflow";
    bool enabled = true;
    std::vector<FlowNode> nodes;
    std::vector<FlowLink> links;
    int nextNodeId = 1;
    int nextLinkId = 1;

    FlowNode* findNode(int id);
    const FlowNode* findNode(int id) const;
    std::vector<const FlowNode*> triggerNodes() const;
    // Targets of a given output pin, in link order.
    std::vector<int> targets(int nodeId, int outputPin) const;
    void removeNode(int nodeId);
    void removeLink(int linkId);
};

// ------------------------------------------------------------------ projects
struct AlertRule {
    bool enabled = false;
    std::string connectionId;    // Slack or Email connection
    std::string target;          // channel (#sla) or e-mail address
    bool onError = true;
    bool onRunFinished = false;
};

struct Project {
    std::string id;
    std::string name = "New project";
    std::string description;
    std::vector<Flow> flows;
    AlertRule alert;

    Flow* findFlow(const std::string& flowId);
};

struct Settings {
    int defaultPollSeconds = 60;
    bool dryRun = false;            // log outbound actions instead of performing them
    int maxRunHistory = 200;
    bool autoStartWatch = false;
    bool confirmDangerousNodes = true;
    bool hideSetupChecklist = false;   // the user waved the first-run steps away
    bool checkForUpdatesOnStart = true;

    // Appearance lives in the main config as well. This keeps a carefully
    // tuned workspace looking the same after an update or on another machine.
    std::string themePreset = "midnight";   // midnight, graphite, light, custom
    std::string customThemeName = "My theme";
    std::string themeAccent = "#7C6CF2";
    std::string themeBackground = "#10131A";
    std::string themeSurface = "#191E29";
    std::string themeText = "#F1F4FA";
    bool compactUi = false;
    float uiScale = 1.0f;
    float uiRounding = 9.0f;
};

// ------------------------------------------------------------------- config
struct Config {
    std::vector<Connection> connections;
    std::vector<Project> projects;
    Settings settings;

    Connection* findConnection(const std::string& id);
    const Connection* findConnection(const std::string& id) const;
    std::vector<const Connection*> connectionsOfKind(ServiceKind kind) const;
    Project* findProject(const std::string& id);

    std::string toJson() const;
    bool fromJson(const std::string& text, std::string& error);

    // Saving keeps the previous versions of config.json next to it, so a wrong
    // Delete followed by a save is not the end of the world.
    bool save(std::string& error) const;
    bool load(std::string& error);
};

// Rotating copies of config.json, newest first. Empty until the second save.
struct ConfigBackup {
    std::string path;
    std::string label;   // "the version before the last save"
};
std::vector<ConfigBackup> configBackups();
bool loadBackup(const std::string& path, Config& out, std::string& error);

// Ready-made project that demonstrates the scenario from the brief:
// e-mail trigger -> sender filter -> subject filter -> AI analysis ->
// AI decision [close / fix] -> AI fix.
Project makeSampleProject(const Config& cfg);

// Starting points a user can pick instead of drawing a graph from scratch.
// Nobody non-technical builds a flow from an empty canvas; they take one that
// already works and change the address in it.
struct ProjectTemplate {
    std::string id;
    std::string name;
    std::string description;
    std::string needs;     // "a mailbox and an AI service"
};
std::vector<ProjectTemplate> projectTemplates();
Project makeTemplateProject(const std::string& templateId, const Config& cfg);

} // namespace sb
