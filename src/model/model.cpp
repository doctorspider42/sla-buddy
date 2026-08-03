#include "model/model.h"

#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <utility>

#include <json.hpp>

#include "core/log.h"
#include "core/paths.h"
#include "core/strutil.h"
#include "model/nodespec.h"

using nlohmann::json;

namespace sb {

// ------------------------------------------------------------- service kinds
const char* serviceKindId(ServiceKind kind) {
    switch (kind) {
        case ServiceKind::Email:      return "email";
        case ServiceKind::Slack:      return "slack";
        case ServiceKind::Sql:        return "sql";
        case ServiceKind::ClaudeCli:  return "claude_cli";
        case ServiceKind::CopilotCli: return "copilot_cli";
        case ServiceKind::OpenAi:     return "openai";
    }
    return "unknown";
}

const char* serviceKindLabel(ServiceKind kind) {
    switch (kind) {
        case ServiceKind::Email:      return "E-mail (IMAP + SMTP)";
        case ServiceKind::Slack:      return "Slack";
        case ServiceKind::Sql:        return "SQL database";
        case ServiceKind::ClaudeCli:  return "Claude CLI";
        case ServiceKind::CopilotCli: return "Copilot CLI";
        case ServiceKind::OpenAi:     return "OpenAI API";
    }
    return "Unknown";
}

bool parseServiceKind(const std::string& id, ServiceKind& out) {
    for (ServiceKind k : allServiceKinds()) {
        if (id == serviceKindId(k)) {
            out = k;
            return true;
        }
    }
    return false;
}

std::vector<ServiceKind> allServiceKinds() {
    return {ServiceKind::Email, ServiceKind::Slack, ServiceKind::Sql,
            ServiceKind::ClaudeCli, ServiceKind::CopilotCli, ServiceKind::OpenAi};
}

bool isAiService(ServiceKind kind) {
    return kind == ServiceKind::ClaudeCli || kind == ServiceKind::CopilotCli ||
           kind == ServiceKind::OpenAi;
}

// --------------------------------------------------------------- param access
static std::string mapParam(const std::map<std::string, std::string>& params,
                            const std::string& key, const std::string& def) {
    auto it = params.find(key);
    if (it == params.end() || it->second.empty()) return def;
    return it->second;
}

static int mapParamInt(const std::map<std::string, std::string>& params, const std::string& key,
                       int def) {
    auto it = params.find(key);
    if (it == params.end()) return def;
    std::string v = trim(it->second);
    if (v.empty()) return def;
    try {
        return std::stoi(v);
    } catch (...) {
        return def;
    }
}

static bool mapParamBool(const std::map<std::string, std::string>& params, const std::string& key,
                         bool def) {
    auto it = params.find(key);
    if (it == params.end()) return def;
    std::string v = toLower(trim(it->second));
    if (v.empty()) return def;
    return v == "1" || v == "true" || v == "yes" || v == "on";
}

std::string Connection::param(const std::string& key, const std::string& def) const {
    return mapParam(params, key, def);
}
int Connection::paramInt(const std::string& key, int def) const { return mapParamInt(params, key, def); }
bool Connection::paramBool(const std::string& key, bool def) const { return mapParamBool(params, key, def); }

std::string FlowNode::param(const std::string& key, const std::string& def) const {
    return mapParam(params, key, def);
}
int FlowNode::paramInt(const std::string& key, int def) const { return mapParamInt(params, key, def); }
bool FlowNode::paramBool(const std::string& key, bool def) const { return mapParamBool(params, key, def); }

// ------------------------------------------------------------------ flow ops
FlowNode* Flow::findNode(int id) {
    for (auto& n : nodes)
        if (n.id == id) return &n;
    return nullptr;
}

const FlowNode* Flow::findNode(int id) const {
    for (const auto& n : nodes)
        if (n.id == id) return &n;
    return nullptr;
}

std::vector<const FlowNode*> Flow::triggerNodes() const {
    std::vector<const FlowNode*> out;
    for (const auto& n : nodes) {
        const NodeSpec* spec = findNodeSpec(n.type);
        if (spec && spec->category == NodeCategory::Trigger) out.push_back(&n);
    }
    return out;
}

std::vector<int> Flow::targets(int nodeId, int outputPin) const {
    std::vector<int> out;
    for (const auto& l : links)
        if (l.fromNode == nodeId && l.fromPin == outputPin) out.push_back(l.toNode);
    return out;
}

void Flow::removeNode(int nodeId) {
    links.erase(std::remove_if(links.begin(), links.end(),
                               [&](const FlowLink& l) {
                                   return l.fromNode == nodeId || l.toNode == nodeId;
                               }),
                links.end());
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(),
                               [&](const FlowNode& n) { return n.id == nodeId; }),
                nodes.end());
}

void Flow::removeLink(int linkId) {
    links.erase(std::remove_if(links.begin(), links.end(),
                               [&](const FlowLink& l) { return l.id == linkId; }),
                links.end());
}

Flow* Project::findFlow(const std::string& flowId) {
    for (auto& f : flows)
        if (f.id == flowId) return &f;
    return nullptr;
}

Connection* Config::findConnection(const std::string& id) {
    for (auto& c : connections)
        if (c.id == id) return &c;
    return nullptr;
}

const Connection* Config::findConnection(const std::string& id) const {
    for (const auto& c : connections)
        if (c.id == id) return &c;
    return nullptr;
}

std::vector<const Connection*> Config::connectionsOfKind(ServiceKind kind) const {
    std::vector<const Connection*> out;
    for (const auto& c : connections)
        if (c.kind == kind) out.push_back(&c);
    return out;
}

Project* Config::findProject(const std::string& id) {
    for (auto& p : projects)
        if (p.id == id) return &p;
    return nullptr;
}

// -------------------------------------------------------------- serialization
static json paramsToJson(const std::map<std::string, std::string>& params) {
    json j = json::object();
    for (const auto& [k, v] : params) j[k] = v;
    return j;
}

static std::map<std::string, std::string> paramsFromJson(const json& j) {
    std::map<std::string, std::string> out;
    if (!j.is_object()) return out;
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (it.value().is_string()) out[it.key()] = it.value().get<std::string>();
        else if (it.value().is_boolean()) out[it.key()] = it.value().get<bool>() ? "true" : "false";
        else if (it.value().is_number()) out[it.key()] = std::to_string(it.value().get<long long>());
    }
    return out;
}

std::string Config::toJson() const {
    json root;
    root["version"] = 1;

    json js;
    js["default_poll_seconds"] = settings.defaultPollSeconds;
    js["dry_run"] = settings.dryRun;
    js["max_run_history"] = settings.maxRunHistory;
    js["auto_start_watch"] = settings.autoStartWatch;
    js["confirm_dangerous_nodes"] = settings.confirmDangerousNodes;
    js["hide_setup_checklist"] = settings.hideSetupChecklist;
    js["check_for_updates_on_start"] = settings.checkForUpdatesOnStart;
    js["theme_preset"] = settings.themePreset;
    js["custom_theme_name"] = settings.customThemeName;
    js["theme_accent"] = settings.themeAccent;
    js["theme_background"] = settings.themeBackground;
    js["theme_surface"] = settings.themeSurface;
    js["theme_text"] = settings.themeText;
    js["compact_ui"] = settings.compactUi;
    js["ui_scale"] = settings.uiScale;
    js["ui_rounding"] = settings.uiRounding;
    root["settings"] = js;

    json jconns = json::array();
    for (const auto& c : connections) {
        json jc;
        jc["id"] = c.id;
        jc["name"] = c.name;
        jc["kind"] = serviceKindId(c.kind);
        jc["params"] = paramsToJson(c.params);
        jconns.push_back(jc);
    }
    root["connections"] = jconns;

    json jprojects = json::array();
    for (const auto& p : projects) {
        json jp;
        jp["id"] = p.id;
        jp["name"] = p.name;
        jp["description"] = p.description;
        json ja;
        ja["enabled"] = p.alert.enabled;
        ja["connection"] = p.alert.connectionId;
        ja["target"] = p.alert.target;
        ja["on_error"] = p.alert.onError;
        ja["on_run_finished"] = p.alert.onRunFinished;
        jp["alert"] = ja;

        json jflows = json::array();
        for (const auto& f : p.flows) {
            json jf;
            jf["id"] = f.id;
            jf["name"] = f.name;
            jf["enabled"] = f.enabled;
            jf["next_node_id"] = f.nextNodeId;
            jf["next_link_id"] = f.nextLinkId;
            json jnodes = json::array();
            for (const auto& n : f.nodes) {
                json jn;
                jn["id"] = n.id;
                jn["type"] = n.type;
                jn["title"] = n.title;
                jn["x"] = n.x;
                jn["y"] = n.y;
                jn["params"] = paramsToJson(n.params);
                jn["choices"] = n.choices;
                jnodes.push_back(jn);
            }
            jf["nodes"] = jnodes;
            json jlinks = json::array();
            for (const auto& l : f.links) {
                json jl;
                jl["id"] = l.id;
                jl["from_node"] = l.fromNode;
                jl["from_pin"] = l.fromPin;
                jl["to_node"] = l.toNode;
                jl["to_pin"] = l.toPin;
                jlinks.push_back(jl);
            }
            jf["links"] = jlinks;
            jflows.push_back(jf);
        }
        jp["flows"] = jflows;
        jprojects.push_back(jp);
    }
    root["projects"] = jprojects;

    return root.dump(2);
}

bool Config::fromJson(const std::string& text, std::string& error) {
    json root;
    try {
        root = json::parse(text, nullptr, true, true);
    } catch (const std::exception& e) {
        error = std::string("config.json is not valid JSON: ") + e.what();
        return false;
    }
    if (!root.is_object()) {
        error = "config.json must contain an object";
        return false;
    }

    Config fresh;
    if (root.contains("settings") && root["settings"].is_object()) {
        const json& js = root["settings"];
        fresh.settings.defaultPollSeconds = js.value("default_poll_seconds", 60);
        fresh.settings.dryRun = js.value("dry_run", false);
        fresh.settings.maxRunHistory = js.value("max_run_history", 200);
        fresh.settings.autoStartWatch = js.value("auto_start_watch", false);
        fresh.settings.confirmDangerousNodes = js.value("confirm_dangerous_nodes", true);
        fresh.settings.hideSetupChecklist = js.value("hide_setup_checklist", false);
        fresh.settings.checkForUpdatesOnStart = js.value("check_for_updates_on_start", true);
        fresh.settings.themePreset = js.value("theme_preset", "midnight");
        fresh.settings.customThemeName = js.value("custom_theme_name", "My theme");
        fresh.settings.themeAccent = js.value("theme_accent", "#7C6CF2");
        fresh.settings.themeBackground = js.value("theme_background", "#10131A");
        fresh.settings.themeSurface = js.value("theme_surface", "#191E29");
        fresh.settings.themeText = js.value("theme_text", "#F1F4FA");
        fresh.settings.compactUi = js.value("compact_ui", false);
        fresh.settings.uiScale = std::clamp(js.value("ui_scale", 1.0f), 0.85f, 1.25f);
        fresh.settings.uiRounding = std::clamp(js.value("ui_rounding", 9.0f), 0.0f, 16.0f);
    }

    if (root.contains("connections") && root["connections"].is_array()) {
        for (const auto& jc : root["connections"]) {
            Connection c;
            c.id = jc.value("id", newId("conn"));
            c.name = jc.value("name", "Connection");
            ServiceKind kind = ServiceKind::Email;
            parseServiceKind(jc.value("kind", "email"), kind);
            c.kind = kind;
            if (jc.contains("params")) c.params = paramsFromJson(jc["params"]);
            fresh.connections.push_back(std::move(c));
        }
    }

    if (root.contains("projects") && root["projects"].is_array()) {
        for (const auto& jp : root["projects"]) {
            Project p;
            p.id = jp.value("id", newId("proj"));
            p.name = jp.value("name", "Project");
            p.description = jp.value("description", "");
            if (jp.contains("alert") && jp["alert"].is_object()) {
                const json& ja = jp["alert"];
                p.alert.enabled = ja.value("enabled", false);
                p.alert.connectionId = ja.value("connection", "");
                p.alert.target = ja.value("target", "");
                p.alert.onError = ja.value("on_error", true);
                p.alert.onRunFinished = ja.value("on_run_finished", false);
            }
            if (jp.contains("flows") && jp["flows"].is_array()) {
                for (const auto& jf : jp["flows"]) {
                    Flow f;
                    f.id = jf.value("id", newId("flow"));
                    f.name = jf.value("name", "Workflow");
                    f.enabled = jf.value("enabled", true);
                    f.nextNodeId = jf.value("next_node_id", 1);
                    f.nextLinkId = jf.value("next_link_id", 1);
                    if (jf.contains("nodes") && jf["nodes"].is_array()) {
                        for (const auto& jn : jf["nodes"]) {
                            FlowNode n;
                            n.id = jn.value("id", 0);
                            n.type = jn.value("type", "");
                            n.title = jn.value("title", n.type);
                            n.x = jn.value("x", 0.0f);
                            n.y = jn.value("y", 0.0f);
                            if (jn.contains("params")) n.params = paramsFromJson(jn["params"]);
                            if (jn.contains("choices") && jn["choices"].is_array())
                                for (const auto& jch : jn["choices"])
                                    if (jch.is_string()) n.choices.push_back(jch.get<std::string>());
                            if (n.id <= 0 || n.type.empty()) continue;
                            f.nextNodeId = std::max(f.nextNodeId, n.id + 1);
                            f.nodes.push_back(std::move(n));
                        }
                    }
                    if (jf.contains("links") && jf["links"].is_array()) {
                        for (const auto& jl : jf["links"]) {
                            FlowLink l;
                            l.id = jl.value("id", 0);
                            l.fromNode = jl.value("from_node", 0);
                            l.fromPin = jl.value("from_pin", 0);
                            l.toNode = jl.value("to_node", 0);
                            l.toPin = jl.value("to_pin", 0);
                            if (!f.findNode(l.fromNode) || !f.findNode(l.toNode)) continue;
                            if (l.id <= 0) l.id = f.nextLinkId;
                            f.nextLinkId = std::max(f.nextLinkId, l.id + 1);
                            f.links.push_back(l);
                        }
                    }
                    p.flows.push_back(std::move(f));
                }
            }
            fresh.projects.push_back(std::move(p));
        }
    }

    *this = std::move(fresh);
    return true;
}

// ---------------------------------------------------------------- backups
static std::string backupPath(int index) {
    return configFile() + "." + std::to_string(index) + ".bak";
}

static constexpr int kBackupCount = 3;

// Keeps the last few versions of config.json next to it. There is no undo for a
// save, so this is the net under "I deleted the flow and closed the app".
static void rotateBackups() {
    std::string previous;
    if (!readFile(configFile(), previous) || trim(previous).empty()) return;
    removeFile(backupPath(kBackupCount));
    for (int i = kBackupCount - 1; i >= 1; --i) {
        // A missing backup is normal on the first saves; rename just fails.
        std::rename(backupPath(i).c_str(), backupPath(i + 1).c_str());
    }
    writeFile(backupPath(1), previous);
}

std::vector<ConfigBackup> configBackups() {
    static const char* labels[] = {"the version before the last save", "two saves ago",
                                   "three saves ago"};
    std::vector<ConfigBackup> out;
    for (int i = 1; i <= kBackupCount; ++i) {
        if (!fileExists(backupPath(i))) continue;
        out.push_back({backupPath(i), labels[i - 1]});
    }
    return out;
}

bool loadBackup(const std::string& path, Config& out, std::string& error) {
    std::string text;
    if (!readFile(path, text)) {
        error = "could not read " + path;
        return false;
    }
    return out.fromJson(text, error);
}

bool Config::save(std::string& error) const {
    if (!ensureDir(configDir())) {
        error = "could not create " + configDir();
        return false;
    }
    rotateBackups();
    std::string path = configFile();
    std::string tmp = path + ".tmp";
    if (!writeFile(tmp, toJson())) {
        error = "could not write " + tmp;
        return false;
    }
    removeFile(path);
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        // Fall back to a direct write; on some filesystems rename can fail.
        if (!writeFile(path, toJson())) {
            error = "could not write " + path;
            return false;
        }
    }
    return true;
}

bool Config::load(std::string& error) {
    std::string text;
    if (!readFile(configFile(), text)) {
        error = "no configuration file yet";
        return false;
    }
    return fromJson(text, error);
}

// ------------------------------------------------------------ sample project
static void place(Flow& flow, const char* type, float x, float y,
                  std::initializer_list<std::pair<const char*, const char*>> params,
                  std::vector<std::string> choices = {}) {
    const NodeSpec* spec = findNodeSpec(type);
    if (!spec) return;
    FlowNode n = makeNode(*spec, flow.nextNodeId++, x, y);
    for (const auto& [k, v] : params) n.params[k] = v;
    if (!choices.empty()) n.choices = std::move(choices);
    flow.nodes.push_back(std::move(n));
}

static void connect(Flow& flow, int fromIdx, int outPin, int toIdx) {
    if (fromIdx < 0 || toIdx < 0 || fromIdx >= (int)flow.nodes.size() ||
        toIdx >= (int)flow.nodes.size())
        return;
    FlowLink l;
    l.id = flow.nextLinkId++;
    l.fromNode = flow.nodes[fromIdx].id;
    l.fromPin = outPin;
    l.toNode = flow.nodes[toIdx].id;
    l.toPin = 0;
    flow.links.push_back(l);
}

// The first connection of every kind, so a ready-made flow points at something
// instead of at "(none selected)".
struct ConnIds {
    std::string mail, slack, ai, sql;
};

static ConnIds firstConnections(const Config& cfg) {
    ConnIds ids;
    for (const auto& c : cfg.connections) {
        if (c.kind == ServiceKind::Email && ids.mail.empty()) ids.mail = c.id;
        if (c.kind == ServiceKind::Slack && ids.slack.empty()) ids.slack = c.id;
        if (c.kind == ServiceKind::Sql && ids.sql.empty()) ids.sql = c.id;
        if (isAiService(c.kind) && ids.ai.empty()) ids.ai = c.id;
    }
    return ids;
}

static Flow buildMailTriageFlow(const ConnIds& ids) {
    Flow f;
    f.id = newId("flow");
    f.name = "Incoming SLA mail";

    place(f, "trigger.email", 40, 260,
          {{"connection", ids.mail.c_str()}, {"folder", "INBOX"}, {"poll_seconds", "60"}});
    place(f, "filter.sender", 330, 260, {{"patterns", "*@client.com"}});
    place(f, "filter.subject", 620, 240, {{"patterns", "[SLA]*\nurgent"}});
    place(f, "ai.process", 910, 220,
          {{"connection", ids.ai.c_str()}, {"output_var", "ai.summary"}});
    place(f, "ai.choice", 1240, 220,
          {{"connection", ids.ai.c_str()}, {"output_var", "ai.decision"}},
          {"close the ticket", "fix it", "mail me"});
    place(f, "action.resolve", 1600, 120, {{"note", "Closed by AI: {{ai.reason}}"}});
    place(f, "ai.agent", 1600, 260, {{"connection", ids.ai.c_str()}});
    place(f, "action.send_email", 1600, 430,
          {{"connection", ids.mail.c_str()},
           {"reply_to_sender", "false"},
           {"subject", "[SLA] Needs a human: {{email.subject}}"},
           {"body", "AI analysis:\n{{ai.summary}}\n\nDecision: {{ai.decision}}\n\n{{email.body}}"}});
    place(f, "action.slack", 1950, 260,
          {{"connection", ids.slack.c_str()},
           {"channel", "#sla-alerts"},
           {"message", ":white_check_mark: Fixed automatically: {{email.subject}}\n{{ai.fix_result}}"}});
    place(f, "action.note", 900, 470, {{"message", "Ignored: {{email.subject}} from {{email.from}}"}});

    // trigger -> sender filter -> subject filter -> AI analysis -> AI decision
    connect(f, 0, 0, 1);
    connect(f, 1, 0, 2);
    connect(f, 1, 1, 9);   // sender does not match -> note
    connect(f, 2, 0, 3);
    connect(f, 2, 1, 9);   // subject does not match -> note
    connect(f, 3, 0, 4);
    connect(f, 4, 0, 5);   // close the ticket
    connect(f, 4, 1, 6);   // fix it
    connect(f, 4, 2, 7);   // mail me
    connect(f, 6, 0, 8);   // fixed -> slack
    connect(f, 6, 1, 7);   // fix failed -> mail me
    return f;
}

static Flow buildSlackRequestFlow(const ConnIds& ids) {
    Flow s;
    s.id = newId("flow");
    s.name = "SLA request on Slack";

    place(s, "trigger.slack", 40, 200,
          {{"connection", ids.slack.c_str()}, {"channel", "#sla"}, {"poll_seconds", "60"}});
    place(s, "filter.field", 360, 200,
          {{"field", "{{slack.text}}"}, {"operator", "contains"}, {"value", "sla"}});
    place(s, "ai.process", 680, 180,
          {{"connection", ids.ai.c_str()},
           {"output_var", "ai.summary"},
           {"prompt", "Answer this support request briefly and concretely.\n\n"
                      "{{slack.user_name}} wrote on Slack:\n{{slack.text}}"}});
    place(s, "action.slack", 1010, 180,
          {{"connection", ids.slack.c_str()},
           {"channel", "{{slack.channel_id}}"},
           {"thread_ts", "{{slack.thread_ts}}"},
           {"message", "{{ai.summary}}"}});
    place(s, "action.note", 680, 380, {{"message", "Not an SLA request: {{slack.text}}"}});

    connect(s, 0, 0, 1);
    connect(s, 1, 0, 2);   // matches -> the AI answers
    connect(s, 1, 1, 4);   // does not match -> just a note
    connect(s, 2, 0, 3);
    connect(s, 2, 1, 4);   // the AI failed -> a note instead of a failed run
    return s;
}

static Flow buildDailyReportFlow(const ConnIds& ids) {
    Flow d;
    d.id = newId("flow");
    d.name = "Daily SLA report";

    // A report is wanted at the hour the team reads it, not 24 hours after
    // somebody happened to press start.
    place(d, "trigger.schedule", 40, 200,
          {{"mode", "at a time of day"},
           {"at_time", "08:30"},
           {"days", "Mon-Fri"},
           {"run_on_start", "false"}});
    place(d, "action.sql", 360, 200,
          {{"connection", ids.sql.c_str()},
           {"query", "SELECT status, count(*) AS tickets FROM tickets\n"
                     "WHERE created_at > date('now', '-1 day')\nGROUP BY status"},
           {"output_var", "sql.result"}});
    place(d, "ai.process", 690, 180,
          {{"connection", ids.ai.c_str()},
           {"output_var", "ai.summary"},
           {"system", "You write short daily reports for a support team."},
           {"prompt", "Turn yesterday's ticket numbers into three sentences a manager can read.\n\n"
                      "{{sql.result}}"}});
    place(d, "action.slack", 1020, 180,
          {{"connection", ids.slack.c_str()},
           {"channel", "#sla-alerts"},
           {"message", ":bar_chart: *SLA report for {{now}}*\n{{ai.summary}}"}});
    place(d, "action.note", 690, 380, {{"message", "The report could not be built: {{error.message}}"}});

    connect(d, 0, 0, 1);
    connect(d, 1, 0, 2);
    connect(d, 1, 1, 4);   // the query failed -> a note instead of a silent gap
    connect(d, 2, 0, 3);
    connect(d, 2, 1, 4);
    return d;
}

// The flow a ticket system pushes into, rather than one that goes looking. It is
// also the tour of the nodes that do the unglamorous work: remember what has been
// handled, read the payload, route on a value, and know what time it is.
static Flow buildIncidentWebhookFlow(const ConnIds& ids) {
    Flow w;
    w.id = newId("flow");
    w.name = "Incident webhook";

    place(w, "trigger.webhook", 40, 260,
          {{"port", "53690"}, {"path", "/tickets"}, {"poll_seconds", "2"}});
    place(w, "control.dedupe", 340, 260,
          {{"key", "{{webhook.json.id}}"}, {"window_hours", "24"}});
    place(w, "ai.extract", 640, 200,
          {{"connection", ids.ai.c_str()},
           {"fields", "priority: one of P1, P2, P3\ncustomer: the company that reported it\n"
                      "summary: one sentence, no more"},
           {"text", "{{webhook.body}}"},
           {"prefix", "ticket"}});
    place(w, "control.route", 980, 200, {{"field", "{{ticket.priority}}"}}, {"P1", "P2"});
    place(w, "filter.business_hours", 1300, 120,
          {{"days", "Mon-Fri"}, {"from", "09:00"}, {"to", "17:00"}});
    place(w, "action.slack", 1620, 60,
          {{"connection", ids.slack.c_str()},
           {"channel", "#sla-alerts"},
           {"message", ":rotating_light: *P1 from {{ticket.customer}}*\n{{ticket.summary}}\n"
                       "Ticket {{webhook.json.id}}"}});
    place(w, "action.send_email", 1620, 240,
          {{"connection", ids.mail.c_str()},
           {"reply_to_sender", "false"},
           {"subject", "[P1 out of hours] {{ticket.customer}}: {{ticket.summary}}"},
           {"body", "A P1 arrived outside working hours.\n\n{{ticket.summary}}\n\n"
                    "Ticket {{webhook.json.id}}\n\n{{webhook.body}}"},
           {"retries", "3"}});
    place(w, "action.slack", 1300, 380,
          {{"connection", ids.slack.c_str()},
           {"channel", "#sla-alerts"},
           {"message", ":inbox_tray: {{ticket.priority}} from {{ticket.customer}} queued: "
                       "{{ticket.summary}}"}});
    place(w, "action.note", 640, 480, {{"message", "Already handled: {{webhook.json.id}}"}});

    connect(w, 0, 0, 1);
    connect(w, 1, 0, 2);   // first time -> read the payload
    connect(w, 1, 1, 8);   // seen before -> a note, not a second answer
    connect(w, 2, 0, 3);
    connect(w, 2, 1, 8);   // the model failed -> a note instead of a failed run
    connect(w, 3, 0, 4);   // P1 -> what time is it?
    connect(w, 3, 1, 7);   // P2 -> queue it
    connect(w, 3, 2, 7);   // anything else -> queue it as well
    connect(w, 4, 0, 5);   // inside working hours -> the channel
    connect(w, 4, 1, 6);   // outside -> wake somebody up by mail
    return w;
}

Project makeSampleProject(const Config& cfg) {
    ConnIds ids = firstConnections(cfg);

    Project p;
    p.id = newId("proj");
    p.name = "SLA - Example client";
    p.description = "Mail triage: filter, let the AI analyse the ticket, then close it or fix it.";
    p.alert.enabled = !ids.slack.empty();
    p.alert.connectionId = ids.slack;
    p.alert.target = "#sla-alerts";

    p.flows.push_back(buildMailTriageFlow(ids));

    // The same idea over Slack. It starts disabled so adding the example cannot
    // poll a workspace that has no bot token yet.
    Flow slack = buildSlackRequestFlow(ids);
    slack.enabled = false;
    p.flows.push_back(std::move(slack));
    return p;
}

std::vector<ProjectTemplate> projectTemplates() {
    return {
        {"mail-triage", "Answer SLA e-mail",
         "A mail arrives, the sender and subject are checked, the AI reads the ticket and then "
         "closes it, fixes it or hands it to a human.",
         "a mailbox and an AI service"},
        {"slack-requests", "Answer SLA requests on Slack",
         "Somebody writes in a channel, the AI answers in the thread. Requests that are not about "
         "SLA are only noted.",
         "a Slack bot and an AI service"},
        {"daily-report", "Daily report from the database",
         "Every weekday at 08:30 a query is run, the AI turns the numbers into three sentences and "
         "posts them to Slack.",
         "a database, an AI service and Slack"},
        {"incident-webhook", "Take incidents from a webhook",
         "A ticket system calls in, the same ticket is never handled twice, the AI pulls out "
         "priority and customer, and a P1 goes to Slack during working hours or by mail outside "
         "them.",
         "an AI service, Slack and a mailbox"},
    };
}

Project makeTemplateProject(const std::string& templateId, const Config& cfg) {
    ConnIds ids = firstConnections(cfg);
    Project p;
    p.id = newId("proj");
    p.alert.enabled = !ids.slack.empty();
    p.alert.connectionId = ids.slack;
    p.alert.target = "#sla-alerts";

    for (const auto& t : projectTemplates()) {
        if (t.id != templateId) continue;
        p.name = t.name;
        p.description = t.description;
    }
    if (p.name.empty()) p.name = "New project";

    if (templateId == "mail-triage") p.flows.push_back(buildMailTriageFlow(ids));
    else if (templateId == "slack-requests") p.flows.push_back(buildSlackRequestFlow(ids));
    else if (templateId == "daily-report") p.flows.push_back(buildDailyReportFlow(ids));
    else if (templateId == "incident-webhook") p.flows.push_back(buildIncidentWebhookFlow(ids));

    // A fresh template is not armed until it has been looked at: it points at
    // example addresses and channels, not at the user's.
    for (auto& flow : p.flows) flow.enabled = false;
    return p;
}

} // namespace sb
