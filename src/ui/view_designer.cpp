// Design stage: the node canvas, the palette and the node inspector.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <imnodes.h>

#include "core/schedule.h"
#include "core/strutil.h"
#include "model/nodespec.h"
#include "ui/app.h"
#include "ui/theme.h"

namespace sb {
namespace {

// imnodes needs globally unique integer ids for pins. Every node reserves a
// block of 64: [1..31] inputs, [32..63] outputs.
constexpr int kPinBlock = 64;
int inputPinId(int nodeId, int index) { return nodeId * kPinBlock + 1 + index; }
int outputPinId(int nodeId, int index) { return nodeId * kPinBlock + 32 + index; }
bool decodePin(int pinId, int& nodeId, int& index, bool& isInput) {
    nodeId = pinId / kPinBlock;
    int offset = pinId % kPinBlock;
    if (offset >= 32) {
        isInput = false;
        index = offset - 32;
    } else {
        isInput = true;
        index = offset - 1;
    }
    return nodeId > 0 && index >= 0;
}

std::string connectionName(const Config& cfg, const std::string& id) {
    const Connection* conn = cfg.findConnection(id);
    return conn ? conn->name : std::string();
}

// One dim line under the node title so the graph is readable without clicking.
std::string nodeSubtitle(const Config& cfg, const FlowNode& node) {
    if (node.type == "trigger.email") {
        std::string name = connectionName(cfg, node.param("connection"));
        return (name.empty() ? "no mailbox" : name) + " / " + node.param("folder", "INBOX") + " - every " +
               humanDuration(node.paramInt("poll_seconds", 60));
    }
    if (node.type == "trigger.schedule") {
        if (node.param("mode", "every N seconds") == "at a time of day") {
            DayMask days = parseDays(node.param("days", "Mon-Fri"));
            int at = 0;
            if (!parseTimeOfDay(node.param("at_time", "08:30"), at)) return "the time is not readable";
            return days.label() + " at " + formatTimeOfDay(at);
        }
        return "every " + humanDuration(node.paramInt("interval_seconds", 300));
    }
    if (node.type == "trigger.webhook")
        return "http://127.0.0.1:" + std::to_string(node.paramInt("port", 53690)) +
               node.param("path", "/sla");
    if (node.type == "trigger.http") {
        std::string items = trim(node.param("items_path"));
        return node.param("method", "GET") + " " + truncate(node.param("url"), 34) +
               (items.empty() ? "" : " - one run per " + items);
    }
    if (node.type == "trigger.file") {
        std::string dir = trim(node.param("directory"));
        if (dir.empty()) return "no folder";
        std::vector<std::string> patterns = parseList(node.param("patterns"));
        return truncate(dir, 34) + (patterns.empty() ? "" : " / " + join(patterns, ", "));
    }
    if (node.type == "trigger.sql") {
        std::string name = connectionName(cfg, node.param("connection"));
        return (name.empty() ? "no database" : name) + " - every " +
               humanDuration(node.paramInt("poll_seconds", 120));
    }
    if (node.type == "trigger.slack") {
        std::string name = connectionName(cfg, node.param("connection"));
        std::string channel = node.param("channel");
        if (channel.empty()) channel = "default channel";
        return (name.empty() ? "no workspace" : name) + " / " + channel + " - every " +
               humanDuration(node.paramInt("poll_seconds", 60));
    }
    if (node.type == "trigger.manual") return "fired by hand";
    if (node.type == "filter.sender" || node.type == "filter.subject") {
        std::vector<std::string> patterns = parseList(node.param("patterns"));
        if (patterns.empty()) return "no pattern - everything passes";
        std::string text = join(patterns, ", ");
        return (node.paramBool("invert", false) ? "block " : "pass ") + truncate(text, 46);
    }
    if (node.type == "filter.field")
        return truncate(node.param("field"), 22) + " " + node.param("operator", "contains") + " " +
               truncate(node.param("value"), 22);
    if (node.type == "filter.business_hours")
        return parseDays(node.param("days", "Mon-Fri")).label() + " " + node.param("from", "09:00") +
               "-" + node.param("to", "17:00");
    if (node.type == "ai.process" || node.type == "ai.choice" || node.type == "ai.agent" ||
        node.type == "ai.extract") {
        std::string name = connectionName(cfg, node.param("connection"));
        std::string base = name.empty() ? "no AI service" : name;
        if (node.type == "ai.process") return base + " -> {{" + node.param("output_var", "ai.result") + "}}";
        if (node.type == "ai.choice")
            return base + " - " + countOf((int)node.choices.size(), "choice");
        if (node.type == "ai.extract") {
            std::vector<std::string> fields = parseList(node.param("fields"));
            return base + " -> {{" + node.param("prefix", "ticket") + ".*}} (" +
                   countOf((int)fields.size(), "field") + ")";
        }
        if (node.paramBool("remote_control", false)) return base + " - a session you take over";
        return base + (node.paramBool("use_worktree", true) ? " - in a git worktree" : " - in place");
    }
    if (node.type == "action.send_email") {
        std::string target = node.paramBool("reply_to_sender", true) ? "reply to sender"
                                                                    : truncate(node.param("to"), 40);
        return target.empty() ? "no recipient" : target;
    }
    if (node.type == "action.slack") {
        std::string channel = node.param("channel");
        if (channel.empty()) channel = connectionName(cfg, node.param("connection")) + " default";
        return channel;
    }
    if (node.type == "action.slack_react") return ":" + node.param("emoji", "eyes") + ": on " +
                                                  truncate(node.param("timestamp"), 30);
    if (node.type == "action.slack_update") return "rewrite " + truncate(node.param("timestamp"), 30);
    if (node.type == "action.file")
        return (node.param("mode", "append a line") == "overwrite the file" ? "overwrite " : "append to ") +
               truncate(node.param("path"), 40);
    if (node.type == "action.sql") return truncate(node.param("query"), 52);
    if (node.type == "action.http") return node.param("method", "POST") + " " + truncate(node.param("url"), 40);
    if (node.type == "action.command") return truncate(node.param("command"), 52);
    if (node.type == "action.resolve") return truncate(node.param("note"), 52);
    if (node.type == "action.note") return truncate(node.param("message"), 52);
    if (node.type == "control.set_var")
        return node.param("name") + " = " + truncate(node.param("value"), 32);
    if (node.type == "control.delay") return humanDuration(node.paramInt("seconds", 30));
    if (node.type == "control.fail") return truncate(node.param("message"), 52);
    if (node.type == "control.stop") return truncate(node.param("message"), 52);
    if (node.type == "control.route")
        return truncate(node.param("field"), 24) + " -> " +
               countOf((int)node.choices.size(), "branch") + " + else";
    if (node.type == "control.dedupe") {
        int hours = node.paramInt("window_hours", 24);
        return truncate(node.param("key"), 30) +
               (hours > 0 ? " for " + humanDuration(hours * 3600.0) : " while running");
    }
    if (node.type == "control.parse_json") {
        std::vector<std::string> fields = parseList(node.param("fields"));
        return "-> {{" + node.param("prefix", "json") + ".*}}" +
               (fields.empty() ? " (everything)" : " (" + countOf((int)fields.size(), "path") + ")");
    }
    return {};
}

// Problems the user should see before starting the watch loop.
std::vector<std::string> nodeWarnings(const Config& cfg, const Flow& flow, const FlowNode& node) {
    std::vector<std::string> warnings;
    const NodeSpec* spec = findNodeSpec(node.type);
    if (!spec) {
        warnings.push_back("unknown node type");
        return warnings;
    }
    for (const auto& param : spec->params) {
        if (param.type != ParamType::ConnectionRef) continue;
        std::string id = node.param(param.key);
        if (id.empty() || !cfg.findConnection(id))
            warnings.push_back("no " + toLower(param.label) + " selected");
    }
    if (spec->dynamicOutputs && node.choices.size() < 2)
        warnings.push_back(node.type == "control.route"
                               ? "a router with one value is a filter - add another, or use a filter"
                               : "a decision needs at least two choices");
    if (spec->category != NodeCategory::Trigger) {
        bool hasInput = false;
        for (const auto& link : flow.links)
            if (link.toNode == node.id) hasInput = true;
        if (!hasInput) warnings.push_back("nothing leads into this node, so it never runs");
    } else {
        if (flow.targets(node.id, 0).empty()) warnings.push_back("this trigger leads nowhere");
    }
    if (node.type == "ai.agent" && trim(node.param("working_dir")).empty())
        warnings.push_back("no working directory - the agent has nothing to fix");
    if (node.type == "ai.agent" && node.paramBool("remote_control", false)) {
        const Connection* agent = cfg.findConnection(node.param("connection"));
        if (agent && trim(agent->param("remote_args")).empty())
            warnings.push_back("no remote control flag on " + agent->name +
                               " - the session only opens on this machine");
    }
    if (node.type == "trigger.slack" && !node.paramBool("ignore_bots", true))
        warnings.push_back("bot messages are included, so this workflow can answer its own posts");
    if (node.type == "trigger.schedule" &&
        node.param("mode", "every N seconds") == "at a time of day") {
        int at = 0;
        if (!parseTimeOfDay(node.param("at_time"), at))
            warnings.push_back("'" + node.param("at_time") + "' is not a time of day (try 08:30)");
        if (!parseDays(node.param("days", "Mon-Fri")).any())
            warnings.push_back("no day is selected, so this never fires");
    }
    if (node.type == "trigger.webhook") {
        if (trim(node.param("secret")).empty())
            warnings.push_back("no shared secret - anything on this machine can start this workflow");
        // Two nodes on one port would fight over it, and only one would ever win.
        for (const auto& other : flow.nodes) {
            if (other.id == node.id || other.type != "trigger.webhook") continue;
            if (other.paramInt("port", 53690) == node.paramInt("port", 53690))
                warnings.push_back("'" + other.title + "' already listens on that port");
        }
    }
    if (node.type == "trigger.http" && trim(node.param("url")).empty())
        warnings.push_back("no URL to check");
    if (node.type == "trigger.file" && trim(node.param("directory")).empty())
        warnings.push_back("no folder to watch");
    if (node.type == "trigger.sql" && trim(node.param("unique_column")).empty())
        warnings.push_back("no unique column - every check handles every row again");
    if (node.type == "ai.extract" && parseList(node.param("fields")).empty())
        warnings.push_back("no fields to extract");
    if (node.type == "action.file" && trim(node.param("path")).empty())
        warnings.push_back("no file to write to");
    if ((node.type == "action.slack_react" || node.type == "action.slack_update") &&
        trim(node.param("timestamp")).empty())
        warnings.push_back("no message id - this node needs the message it should act on");
    // Waiting happens on one of the engine's worker threads, so a long wait is a
    // decision about the whole app, not only about this branch.
    if (node.type == "control.delay" && node.paramInt("seconds", 30) > 600)
        warnings.push_back("a wait this long keeps one of the six workers busy the whole time");
    if (node.type == "filter.business_hours") {
        int from = 0, to = 0;
        if (!parseTimeOfDay(node.param("from"), from) || !parseTimeOfDay(node.param("to"), to))
            warnings.push_back("the working hours are not two times of day (try 09:00 and 17:00)");
    }
    return warnings;
}

// One warning of one node, so the toolbar can offer the whole flow as a list.
struct FlowProblem {
    int nodeId = 0;
    std::string nodeTitle;
    std::string warning;
};

std::vector<FlowProblem> flowProblems(const Config& cfg, const Flow& flow) {
    std::vector<FlowProblem> problems;
    for (const auto& node : flow.nodes)
        for (const auto& warning : nodeWarnings(cfg, flow, node))
            problems.push_back({node.id, node.title, warning});
    return problems;
}

// Selecting the node is what feeds the inspector; the panning only makes sure
// the user can see on the canvas what was just selected.
void focusNode(App& app, int nodeId) {
    app.selectedNodeId = nodeId;
    ImNodes::EditorContextMoveToNode(nodeId);
    // MoveToNode parks the node in the very corner of the viewport, where its
    // title bar sits half under the toolbar - nudge it inside.
    ImVec2 panning = ImNodes::EditorContextGetPanning();
    ImNodes::EditorContextResetPanning(ImVec2(panning.x + 60.0f, panning.y + 60.0f));
    app.canvasNeedsLayout = false;   // the fit-view pass would undo the panning
}

// Params the settings list leaves out because another switch made them
// irrelevant; they are not worth checking for variables either.
bool paramHidden(const FlowNode& node, const ParamSpec& param) {
    if (node.type == "action.send_email" && param.key == "to" &&
        node.paramBool("reply_to_sender", true))
        return true;   // the recipient comes from the trigger
    if (node.type == "ai.agent" && param.key == "worktree_label" &&
        !node.paramBool("use_worktree", true))
        return true;
    if (node.type == "ai.agent" && param.key == "timeout_seconds" &&
        node.paramBool("remote_control", false))
        return true;   // nobody times out a session a person is sitting in
    return false;
}

// The {{name}} placeholders a text field refers to. Anything that does not read
// like a variable name is skipped: a JSON body or a shell command can carry
// braces that were never meant as placeholders.
std::vector<std::string> templatePlaceholders(const std::string& text) {
    std::vector<std::string> names;
    size_t i = 0;
    while (i + 1 < text.size()) {
        if (text[i] != '{' || text[i + 1] != '{') {
            ++i;
            continue;
        }
        size_t end = text.find("}}", i + 2);
        if (end == std::string::npos) break;
        std::string name = trim(text.substr(i + 2, end - i - 2));
        i = end + 2;
        if (name.empty() || name.size() > 64) continue;
        bool plausible = true;
        for (char c : name)
            if (!std::isalnum((unsigned char)c) && c != '.' && c != '_' && c != '-')
                plausible = false;
        if (plausible) names.push_back(name);
    }
    return names;
}

// Fields a {{variable}} can be dropped into.
bool isTextField(ParamType type) {
    return type == ParamType::Text || type == ParamType::Template ||
           type == ParamType::Multiline || type == ParamType::List;
}

// Which settings field the user was last typing in, and where the caret stood.
// Clicking a variable chip takes the focus away from the field, so the position
// has to be remembered from the frame before rather than looked up on the click.
struct FieldFocus {
    int nodeId = 0;
    std::string key;
    ImGuiID widgetId = 0;
    int start = 0;   // byte offsets into the field, selection included
    int end = 0;
};

FieldFocus& fieldFocus() {
    static FieldFocus focus;
    return focus;
}

// Records the caret of the settings field that was just drawn, if it is the one
// being edited.
void rememberCaret(int nodeId, const ParamSpec& param) {
    ImGuiID id = ImGui::GetItemID();
    ImGuiInputTextState* state = ImGui::GetInputTextState(id);
    if (!state) return;
    FieldFocus& focus = fieldFocus();
    focus.nodeId = nodeId;
    focus.key = param.key;
    focus.widgetId = id;
    focus.start = std::min(state->GetSelectionStart(), state->GetSelectionEnd());
    focus.end = std::max(state->GetSelectionStart(), state->GetSelectionEnd());
}

// A field that was typed into keeps a copy of its text, which InputText writes
// back over the buffer on the frame it loses focus. That copy is stale the
// moment a chip is written into the field, so it is dropped.
void dropPendingWriteBack(ImGuiID widgetId) {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx && widgetId != 0 && ctx->InputTextDeactivatedState.ID == widgetId)
        ctx->InputTextDeactivatedState.ID = 0;
}

// Writes `text` over the remembered selection of `value`, or at the caret when
// nothing is selected. Returns where the caret ends up.
int insertAtCaret(std::string& value, const FieldFocus& focus, const std::string& text) {
    size_t start = std::min((size_t)std::max(0, focus.start), value.size());
    size_t end = std::min((size_t)std::max(0, focus.end), value.size());
    if (end < start) std::swap(start, end);
    value = value.substr(0, start) + text + value.substr(end);
    return (int)(start + text.size());
}

bool isKnownVariable(const std::string& name, const std::set<std::string>& known) {
    if (known.count(name)) return true;
    // Namespaces the engine fills in at run time, with names that cannot be read
    // off the graph: a SQL trigger yields one variable per column, an action
    // writes its own result. Warning about these would fire on correct flows.
    for (const char* prefix : {"row.", "sql.", "http.", "command.", "error.", "ai.", "webhook.",
                               "item.", "file.", "json.", "dedupe.", "route."})
        if (name.rfind(prefix, 0) == 0) return true;
    return false;
}

// `pos` is a grid-space position, unless screenSpace is set - imnodes has no
// screen-to-grid helper, so the node is placed and then read back next frame.
void drawPalettePopup(App& app, Flow& flow, ImVec2 pos, bool screenSpace = false) {
    ImGui::SetNextItemWidth(240.0f);
    ImGui::InputTextWithHint("##palettefilter", "search nodes...", &app.paletteFilter);
    ImGui::Separator();

    NodeCategory categories[] = {NodeCategory::Trigger, NodeCategory::Filter, NodeCategory::Ai,
                                 NodeCategory::Action, NodeCategory::Control};
    for (NodeCategory category : categories) {
        std::vector<const NodeSpec*> matches;
        for (const auto& spec : nodeSpecs()) {
            if (spec.category != category) continue;
            if (!app.paletteFilter.empty() && !containsCI(spec.label, app.paletteFilter) &&
                !containsCI(spec.description, app.paletteFilter))
                continue;
            matches.push_back(&spec);
        }
        if (matches.empty()) continue;

        ImVec4 color = ImGui::ColorConvertU32ToFloat4(categoryColorSelected(category));
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(categoryLabel(category));
        ImGui::PopStyleColor();
        for (const auto* spec : matches) {
            if (ImGui::MenuItem(spec->label.c_str())) {
                FlowNode node = makeNode(*spec, flow.nextNodeId++, pos.x, pos.y);
                flow.nodes.push_back(node);
                if (screenSpace) ImNodes::SetNodeScreenSpacePos(node.id, pos);
                else ImNodes::SetNodeGridSpacePos(node.id, pos);
                app.selectedNodeId = node.id;
                app.markDirty();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(320.0f);
                ImGui::TextUnformatted(spec->description.c_str());
                if (spec->dangerous) {
                    ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
                    ImGui::TextUnformatted("acts on the outside world");
                    ImGui::PopStyleColor();
                }
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        ImGui::Separator();
    }
}

// Left-to-right layered layout, used by "Tidy up".
void autoLayout(Flow& flow) {
    std::map<int, int> depth;
    for (const auto* trigger : flow.triggerNodes()) depth[trigger->id] = 0;
    // Longest path from any trigger; a few passes are enough for sane graphs.
    for (int pass = 0; pass < 32; ++pass) {
        bool changed = false;
        for (const auto& link : flow.links) {
            auto from = depth.find(link.fromNode);
            if (from == depth.end()) continue;
            int candidate = from->second + 1;
            auto to = depth.find(link.toNode);
            if (to == depth.end() || to->second < candidate) {
                depth[link.toNode] = candidate;
                changed = true;
            }
        }
        if (!changed) break;
    }
    std::map<int, int> perColumn;
    for (auto& node : flow.nodes) {
        int column = depth.count(node.id) ? depth[node.id] : 0;
        int row = perColumn[column]++;
        node.x = 40.0f + column * 330.0f;
        node.y = 60.0f + row * 190.0f;
        ImNodes::SetNodeGridSpacePos(node.id, ImVec2(node.x, node.y));
    }
}

void drawCanvas(App& app, Project& project, Flow& flow) {
    Config& cfg = app.config();

    // ---- toolbar -------------------------------------------------------
    ImGui::BeginChild("##canvastools", ImVec2(0, ImGui::GetFrameHeight() + 14.0f));
    if (ImGui::Button("+ Add node")) ImGui::OpenPopup("##palette");
    if (ImGui::BeginPopup("##palette")) {
        drawPalettePopup(app, flow, ImVec2(60.0f, 60.0f));
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Tidy up")) {
        autoLayout(flow);
        app.markDirty();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Arrange the nodes left to right by depth.");
    ImGui::SameLine();

    std::vector<const FlowNode*> triggers = flow.triggerNodes();
    bool canTest = !triggers.empty();
    if (!canTest) ImGui::BeginDisabled();
    if (ImGui::Button("Test run")) {
        if (triggers.size() == 1) {
            app.engine().runManually(project.id, flow.id, triggers.front()->id);
            app.view = View::Watch;
            app.setStatus("test run started - follow it in Overview");
        } else {
            ImGui::OpenPopup("##pickTrigger");
        }
    }
    if (!canTest) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(canTest ? "Run this workflow once, right now, and watch every step."
                                  : "Add a trigger node first.");
    if (ImGui::BeginPopup("##pickTrigger")) {
        ImGui::TextDisabled("Which trigger?");
        for (const auto* trigger : triggers) {
            if (ImGui::MenuItem(trigger->title.c_str())) {
                app.engine().runManually(project.id, flow.id, trigger->id);
                app.view = View::Watch;
                app.setStatus("test run started");
            }
        }
        ImGui::EndPopup();
    }

    ImGui::SameLine();
    if (ImGui::Button("Fit view")) app.canvasNeedsLayout = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Scroll back to the start of the workflow.");

    std::vector<FlowProblem> problems = flowProblems(cfg, flow);
    std::string verdict = "the workflow looks complete";
    if (!problems.empty())
        verdict = countOf((int)problems.size(), "thing") + " to fix before this runs";
    float verdictWidth = ImGui::CalcTextSize(verdict.c_str()).x;
    if (!problems.empty()) verdictWidth += ImGui::GetStyle().FramePadding.x * 2.0f;
    // Measured against the end of the last button, not the start of the line -
    // otherwise the flow name is drawn straight through the verdict on the right.
    float labelStart = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x +
                       ImGui::GetStyle().ItemSpacing.x;
    float labelRoom = ImGui::GetContentRegionMax().x - labelStart - verdictWidth - 30.0f;
    float charWidth = std::max(1.0f, ImGui::CalcTextSize("M").x);
    if (labelRoom > 80.0f) {
        ImGui::SameLine();
        ImGui::TextDisabled("|  %s",
                            truncate(project.name + " / " + flow.name,
                                     (size_t)std::max(6.0f, labelRoom / charWidth - 4.0f))
                                .c_str());
    }
    ImGui::SameLine(ImGui::GetContentRegionMax().x - verdictWidth - 8.0f);
    if (problems.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorSuccess());
        ImGui::TextUnformatted(verdict.c_str());
        ImGui::PopStyleColor();
    } else {
        // A toolbar is no place for an alarm: the count keeps the flat look of a
        // label and only grows a frame under the pointer.
        ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        if (ImGui::Button(verdict.c_str())) ImGui::OpenPopup("##problems");
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("List everything that is still missing.");
    }
    if (ImGui::BeginPopup("##problems")) {
        ImGui::TextDisabled("click one to select the node and bring it into view");
        ImGui::Separator();
        float spacing = ImGui::GetStyle().ItemSpacing.x;
        float widest = 0.0f;
        for (const auto& problem : problems)
            widest = std::max(widest, ImGui::CalcTextSize(problem.nodeTitle.c_str()).x + spacing +
                                          ImGui::CalcTextSize(problem.warning.c_str()).x);
        // Long flows would otherwise push the list past the bottom of the screen.
        bool scrolls = problems.size() > 12;
        if (scrolls) {
            float height = ImGui::GetTextLineHeightWithSpacing() * 12.0f;
            ImGui::BeginChild("##problemlist", ImVec2(widest + spacing, height));
        }
        for (size_t i = 0; i < problems.size(); ++i) {
            const FlowProblem& problem = problems[i];
            ImGui::PushID((int)i);
            if (ImGui::Selectable("##problem", problem.nodeId == app.selectedNodeId,
                                  ImGuiSelectableFlags_None, ImVec2(widest, 0.0f))) {
                focusNode(app, problem.nodeId);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextUnformatted(problem.nodeTitle.c_str());
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
            ImGui::TextUnformatted(problem.warning.c_str());
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
        if (scrolls) ImGui::EndChild();
        ImGui::EndPopup();
    }
    ImGui::EndChild();

    // ---- editor --------------------------------------------------------
    ImNodes::BeginNodeEditor();

    if (app.canvasNeedsLayout) {
        for (const auto& node : flow.nodes) ImNodes::SetNodeGridSpacePos(node.id, ImVec2(node.x, node.y));
        // Put the first node near the top left corner of the viewport.
        float minX = 0.0f, minY = 0.0f;
        bool first = true;
        for (const auto& node : flow.nodes) {
            if (first || node.x < minX) minX = node.x;
            if (first || node.y < minY) minY = node.y;
            first = false;
        }
        ImNodes::EditorContextResetPanning(ImVec2(40.0f - minX, 40.0f - minY));
        app.canvasNeedsLayout = false;
    }

    for (auto& node : flow.nodes) {
        const NodeSpec* spec = findNodeSpec(node.type);
        NodeCategory category = spec ? spec->category : NodeCategory::Control;
        ImNodes::PushColorStyle(ImNodesCol_TitleBar, categoryColor(category));
        ImNodes::PushColorStyle(ImNodesCol_TitleBarHovered, categoryColorHovered(category));
        ImNodes::PushColorStyle(ImNodesCol_TitleBarSelected, categoryColorSelected(category));

        ImNodes::BeginNode(node.id);
        ImNodes::BeginNodeTitleBar();
        ImGui::TextUnformatted(node.title.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", categoryShort(category));
        ImNodes::EndNodeTitleBar();

        ImGui::Dummy(ImVec2(250.0f, 1.0f));
        std::string subtitle = nodeSubtitle(cfg, node);
        if (!subtitle.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorMuted());
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 250.0f);
            ImGui::TextUnformatted(subtitle.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        }

        int inputs = nodeInputCount(node);
        for (int i = 0; i < inputs; ++i) {
            ImNodes::BeginInputAttribute(inputPinId(node.id, i));
            ImGui::TextUnformatted("in");
            ImNodes::EndInputAttribute();
        }

        std::vector<std::string> outputs = nodeOutputs(node);
        bool hasErrorPin = spec && spec->canFail;
        for (size_t i = 0; i < outputs.size(); ++i) {
            ImNodes::BeginOutputAttribute(outputPinId(node.id, (int)i));
            bool isError = hasErrorPin && i + 1 == outputs.size();
            float textWidth = ImGui::CalcTextSize(outputs[i].c_str()).x;
            ImGui::Indent(std::max(10.0f, 250.0f - textWidth));
            if (isError) ImGui::PushStyleColor(ImGuiCol_Text, colorDanger());
            ImGui::TextUnformatted(outputs[i].c_str());
            if (isError) ImGui::PopStyleColor();
            ImGui::Unindent(std::max(10.0f, 250.0f - textWidth));
            ImNodes::EndOutputAttribute();
        }

        std::vector<std::string> warnings = nodeWarnings(cfg, flow, node);
        if (!warnings.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 250.0f);
            ImGui::TextUnformatted(("! " + warnings.front()).c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
        }

        ImNodes::EndNode();
        ImNodes::PopColorStyle();
        ImNodes::PopColorStyle();
        ImNodes::PopColorStyle();
    }

    for (const auto& link : flow.links) {
        const FlowNode* from = flow.findNode(link.fromNode);
        bool isErrorLink = false;
        if (from) {
            const NodeSpec* spec = findNodeSpec(from->type);
            std::vector<std::string> outputs = nodeOutputs(*from);
            isErrorLink = spec && spec->canFail && link.fromPin + 1 == (int)outputs.size();
        }
        if (isErrorLink) {
            ImVec4 danger = colorDanger();
            ImNodes::PushColorStyle(ImNodesCol_Link, ImGui::ColorConvertFloat4ToU32(danger));
        }
        ImNodes::Link(link.id, outputPinId(link.fromNode, link.fromPin),
                      inputPinId(link.toNode, link.toPin));
        if (isErrorLink) ImNodes::PopColorStyle();
    }

    ImNodes::MiniMap(0.16f, ImNodesMiniMapLocation_BottomRight);
    ImNodes::EndNodeEditor();

    // ---- interaction ---------------------------------------------------
    // imnodes asserts on a null out-parameter, so these two are always passed.
    int hoveredNodeProbe = 0, hoveredLinkProbe = 0;
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Right) &&
        !ImNodes::IsNodeHovered(&hoveredNodeProbe) && !ImNodes::IsLinkHovered(&hoveredLinkProbe)) {
        ImGui::OpenPopup("##canvasmenu");
    }
    if (ImGui::BeginPopup("##canvasmenu")) {
        drawPalettePopup(app, flow, ImGui::GetMousePosOnOpeningCurrentPopup(), true);
        ImGui::EndPopup();
    }

    int startPin = 0, endPin = 0;
    if (ImNodes::IsLinkCreated(&startPin, &endPin)) {
        int fromNode = 0, fromIndex = 0, toNode = 0, toIndex = 0;
        bool fromIsInput = false, toIsInput = false;
        decodePin(startPin, fromNode, fromIndex, fromIsInput);
        decodePin(endPin, toNode, toIndex, toIsInput);
        if (fromIsInput) {   // dragged from an input to an output
            std::swap(fromNode, toNode);
            std::swap(fromIndex, toIndex);
        }
        if (fromNode != toNode) {
            // One target per input pin keeps the graph readable; replace instead
            // of stacking links.
            bool duplicate = false;
            for (const auto& link : flow.links)
                if (link.fromNode == fromNode && link.fromPin == fromIndex && link.toNode == toNode)
                    duplicate = true;
            if (!duplicate) {
                FlowLink link;
                link.id = flow.nextLinkId++;
                link.fromNode = fromNode;
                link.fromPin = fromIndex;
                link.toNode = toNode;
                link.toPin = std::max(0, toIndex);
                flow.links.push_back(link);
                app.markDirty();
            }
        }
    }

    int destroyedLink = 0;
    if (ImNodes::IsLinkDestroyed(&destroyedLink)) {
        flow.removeLink(destroyedLink);
        app.markDirty();
    }

    int hoveredNode = 0;
    if (ImNodes::IsNodeHovered(&hoveredNode) && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        app.selectedNodeId = hoveredNode;

    // Delete and Backspace only belong to the canvas when the canvas is what the
    // user is working in. Without this, every Backspace typed into a field of
    // the inspector deleted the node that field belongs to.
    bool typing = ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive();
    bool canvasHasTheKeys = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) ||
                            ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    if (!typing && canvasHasTheKeys &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        int selectedLinks = ImNodes::NumSelectedLinks();
        int selectedNodes = ImNodes::NumSelectedNodes();
        if (selectedLinks > 0) {
            std::vector<int> ids((size_t)selectedLinks);
            ImNodes::GetSelectedLinks(ids.data());
            for (int id : ids) flow.removeLink(id);
            ImNodes::ClearLinkSelection();
            app.markDirty();
        }
        if (selectedNodes > 0) {
            std::vector<int> ids((size_t)selectedNodes);
            ImNodes::GetSelectedNodes(ids.data());
            for (int id : ids) flow.removeNode(id);
            ImNodes::ClearNodeSelection();
            if (std::find(ids.begin(), ids.end(), app.selectedNodeId) != ids.end())
                app.selectedNodeId = 0;
            app.markDirty();
        }
    }

    // Persist node positions after a drag.
    for (auto& node : flow.nodes) {
        ImVec2 pos = ImNodes::GetNodeGridSpacePos(node.id);
        if (std::fabs(pos.x - node.x) > 0.5f || std::fabs(pos.y - node.y) > 0.5f) {
            node.x = pos.x;
            node.y = pos.y;
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) app.markDirty();
        }
    }
}

void drawChoiceEditor(App& app, FlowNode& node) {
    sectionHeader("Choices (one output each)");
    textWrappedMuted("The AI must pick exactly one. Keep them short and unambiguous - they are "
                     "sent to the model verbatim.");
    int removeIndex = -1;
    for (size_t i = 0; i < node.choices.size(); ++i) {
        ImGui::PushID((int)i);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 34.0f);
        if (ImGui::InputText("##choice", &node.choices[i])) app.markDirty();
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) removeIndex = (int)i;
        ImGui::PopID();
    }
    if (removeIndex >= 0) {
        // Links hanging off the removed output would point at the wrong branch.
        Flow* flow = app.selectedFlow();
        if (flow) {
            flow->links.erase(std::remove_if(flow->links.begin(), flow->links.end(),
                                             [&](const FlowLink& link) {
                                                 return link.fromNode == node.id &&
                                                        link.fromPin == removeIndex;
                                             }),
                              flow->links.end());
            for (auto& link : flow->links)
                if (link.fromNode == node.id && link.fromPin > removeIndex) --link.fromPin;
        }
        node.choices.erase(node.choices.begin() + removeIndex);
        app.markDirty();
    }
    if (ImGui::Button("+ Add choice")) {
        node.choices.push_back("new choice");
        app.markDirty();
    }
}

void drawInspector(App& app, Flow& flow) {
    FlowNode* node = app.selectedNode();
    if (!node) {
        sectionHeader("Nothing selected");
        textWrappedMuted("Click a node to edit it. Right-click the canvas to add one.\n\n"
                         "Drag from an output pin to an input pin to connect two nodes. "
                         "Ctrl-click a link to detach it, Delete removes the selection.");
        sectionHeader("The example scenario");
        textWrappedMuted("E-mail arrives -> filter by sender -> filter by subject -> AI reads the "
                         "ticket -> AI decides [close / fix / escalate] -> the chosen branch runs.");
        return;
    }

    const NodeSpec* spec = findNodeSpec(node->type);
    if (!spec) {
        ImGui::TextColored(colorDanger(), "unknown node type '%s'", node->type.c_str());
        return;
    }

    ImVec4 categoryTint = ImGui::ColorConvertU32ToFloat4(categoryColorSelected(spec->category));
    badge(categoryShort(spec->category), categoryTint);
    ImGui::SameLine();
    ImGui::TextDisabled("%s", spec->type.c_str());

    if (ImGui::InputText("Title##nodetitle", &node->title)) app.markDirty();
    textWrappedMuted(spec->description);

    std::vector<std::string> warnings = nodeWarnings(app.config(), flow, *node);
    if (!warnings.empty()) {
        ImGui::Spacing();
        for (const auto& warning : warnings) {
            ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
            ImGui::TextWrapped("! %s", warning.c_str());
            ImGui::PopStyleColor();
        }
    }

    sectionHeader("Settings");
    const ParamSpec* firstTextField = nullptr;
    bool hasAdvanced = false;
    // Everything needed to get the node running is drawn straight away; retries,
    // blind copies and TLS switches wait behind one fold, the way the connection
    // editor already does it.
    auto drawParams = [&](bool advanced) {
        for (const auto& param : spec->params) {
            if (param.type == ParamType::ChoiceList) continue;
            if (paramHidden(*node, param)) continue;
            if (param.advanced != advanced) {
                hasAdvanced = hasAdvanced || param.advanced;
                continue;
            }
            if (drawParamEditor(app, param, node->params, std::to_string(node->id) + "_"))
                app.markDirty();
            if (!isTextField(param.type)) continue;
            // Without a caret to go by, a chip lands in the first field that is
            // meant to carry {{variables}} - dropping one into, say, a folder name
            // just because it happens to be the first text box would be a surprise.
            if (!firstTextField &&
                (param.type == ParamType::Template || param.type == ParamType::Multiline))
                firstTextField = &param;
            rememberCaret(node->id, param);
        }
    };
    drawParams(false);
    if (spec->dynamicOutputs) drawChoiceEditor(app, *node);
    if (hasAdvanced && ImGui::CollapsingHeader("More settings")) drawParams(true);

    // ---- variables ------------------------------------------------------
    sectionHeader("Variables");
    std::set<std::string> available;
    for (const auto& other : flow.nodes) {
        if (other.id == node->id) continue;
        for (const auto& name : nodeProducedVariables(other)) available.insert(name);
    }
    for (const char* builtin : {"run.id", "project.name", "flow.name", "now"}) available.insert(builtin);

    std::vector<std::string> produced = nodeProducedVariables(*node);
    // A field of a node may well name what that same node defines, so its own
    // variables count as known here.
    std::set<std::string> known = available;
    for (const auto& name : produced) known.insert(name);

    std::vector<std::string> unknown;
    for (const auto& param : spec->params) {
        if (param.type != ParamType::Template && param.type != ParamType::Multiline) continue;
        if (paramHidden(*node, param)) continue;
        for (const auto& name : templatePlaceholders(node->param(param.key))) {
            if (isKnownVariable(name, known)) continue;
            if (std::find(unknown.begin(), unknown.end(), name) == unknown.end())
                unknown.push_back(name);
        }
    }
    if (!unknown.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorDanger());
        for (const auto& name : unknown)
            ImGui::TextWrapped("! nothing here defines {{%s}}, so it will be sent exactly as it "
                               "is written",
                               name.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    if (!produced.empty()) {
        ImGui::TextDisabled("this node defines:");
        for (const auto& name : produced) {
            ImGui::Bullet();
            ImGui::SameLine();
            ImGui::TextUnformatted(("{{" + name + "}}").c_str());
        }
    }
    if (!available.empty()) {
        // A chip belongs in a field, not on the clipboard: the click writes it
        // where the caret was left, and only falls back to copying when the node
        // has no text field at all to write into.
        const ParamSpec* target = nullptr;
        bool atCaret = false;
        if (fieldFocus().nodeId == node->id) {
            for (const auto& param : spec->params) {
                if (param.key != fieldFocus().key || !isTextField(param.type)) continue;
                if (paramHidden(*node, param)) continue;
                target = &param;
                atCaret = true;
            }
        }
        if (!target) target = firstTextField;

        if (target)
            ImGui::TextDisabled("click one to put it in '%s':", target->label.c_str());
        else
            ImGui::TextDisabled("available here (click one to copy it):");

        // Chips rather than a wall of text: a dotted name is easier to paste
        // than to retype without a typo.
        std::vector<std::string> chips;
        for (const auto& name : available) chips.push_back("{{" + name + "}}");
        ImGuiStyle& style = ImGui::GetStyle();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, colorMuted());
        float rightEdge = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
        for (size_t i = 0; i < chips.size(); ++i) {
            ImGui::PushID((int)i);
            if (ImGui::SmallButton(chips[i].c_str())) {
                if (target) {
                    std::string& destination = node->params[target->key];
                    FieldFocus& focus = fieldFocus();
                    int caret = 0;
                    if (atCaret) {
                        caret = insertAtCaret(destination, focus, chips[i]);
                    } else {
                        destination += chips[i];
                        caret = (int)destination.size();
                    }
                    dropPendingWriteBack(focus.widgetId);
                    // Leave the caret behind what was just written, so a second
                    // chip lands after the first instead of over it.
                    focus.nodeId = node->id;
                    focus.key = target->key;
                    focus.start = focus.end = caret;
                    atCaret = true;
                    app.markDirty();
                    app.setStatus(chips[i] + " written into '" + target->label +
                                  "' - right-click a chip to copy it instead");
                } else {
                    ImGui::SetClipboardText(chips[i].c_str());
                    app.setStatus(chips[i] + " copied - paste it into any text field");
                }
            }
            if (target && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                ImGui::SetClipboardText(chips[i].c_str());
                app.setStatus(chips[i] + " copied to the clipboard");
            }
            ImGui::PopID();
            if (i + 1 < chips.size()) {
                float chipWidth = ImGui::CalcTextSize(chips[i + 1].c_str()).x +
                                  style.FramePadding.x * 2.0f;
                if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + chipWidth < rightEdge)
                    ImGui::SameLine();
            }
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, colorDanger());
    if (ImGui::Button("Delete this node", ImVec2(-FLT_MIN, 0))) {
        flow.removeNode(node->id);
        app.selectedNodeId = 0;
        app.markDirty();
    }
    ImGui::PopStyleColor();
}

} // namespace

void drawDesignView(App& app) {
    ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV |
                            ImGuiTableFlags_NoSavedSettings;
    if (!ImGui::BeginTable("##designlayout", 3, flags)) return;
    ImGui::TableSetupColumn("projects", ImGuiTableColumnFlags_WidthFixed, 290.0f);
    ImGui::TableSetupColumn("canvas", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("inspector", ImGuiTableColumnFlags_WidthFixed, 400.0f);
    ImGui::TableNextRow();

    ImGui::TableSetColumnIndex(0);
    ImGui::BeginChild("##projectscol", ImVec2(0, 0));
    drawProjectsPanel(app);
    ImGui::EndChild();

    ImGui::TableSetColumnIndex(1);
    Project* project = app.selectedProject();
    Flow* flow = app.selectedFlow();
    ImGui::BeginChild("##canvascol", ImVec2(0, 0));
    if (project && flow) {
        drawCanvas(app, *project, *flow);
    } else if (project) {
        ImGui::Dummy(ImVec2(0, 40));
        ImGui::SetCursorPosX(30.0f);
        textWrappedMuted("This project has no workflow yet. Add one on the left to start drawing.");
    } else {
        ImGui::Dummy(ImVec2(0, 40));
        ImGui::SetCursorPosX(30.0f);
        textWrappedMuted("Create a project on the left, then add a workflow to it.");
    }
    ImGui::EndChild();

    ImGui::TableSetColumnIndex(2);
    ImGui::BeginChild("##inspectorcol", ImVec2(0, 0));
    if (flow) drawInspector(app, *flow);
    ImGui::EndChild();

    ImGui::EndTable();
}

} // namespace sb
