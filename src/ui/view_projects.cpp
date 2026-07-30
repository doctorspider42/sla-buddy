// Project / flow tree, the shared parameter editor and the raw log view.
#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "core/log.h"
#include "core/paths.h"
#include "core/strutil.h"
#include "model/nodespec.h"
#include "services/slack_service.h"
#include "ui/app.h"
#include "ui/theme.h"

namespace sb {
namespace {

// Remembers which password fields the user chose to reveal.
std::set<std::string>& revealedFields() {
    static std::set<std::string> revealed;
    return revealed;
}

std::string paramLabel(const ParamSpec& spec, const std::string& idPrefix) {
    return spec.label + "##" + idPrefix + spec.key;
}

// The projects panel is ~290 px wide and ImGui draws labels to the right of the
// widget, where they get cut off ("Channel o..."), so there the label goes on
// its own line above a full-width field.
void fieldLabel(const char* text) {
    textMuted(text);
}

// ------------------------------------------------------- Slack channel picker
// The list is fetched once per connection on a worker thread and then kept for
// the session: a picker is opened far more often than a workspace gains a
// channel, and "refresh" is right there for the day it does.
struct ChannelList {
    bool loading = false;
    bool loaded = false;
    std::string error;
    std::vector<SlackChannel> channels;
};

std::mutex& channelMutex() {
    static std::mutex mutex;
    return mutex;
}

std::map<std::string, ChannelList>& channelLists() {
    static std::map<std::string, ChannelList> lists;
    return lists;
}

void requestChannels(const Connection& connection, bool force) {
    {
        std::lock_guard<std::mutex> lock(channelMutex());
        ChannelList& list = channelLists()[connection.id];
        if (list.loading || (list.loaded && !force)) return;
        list.loading = true;
        list.error.clear();
    }
    // A copy travels to the thread: the user may keep editing the connection
    // while Slack is being asked.
    std::thread([connection] {
        std::vector<SlackChannel> channels;
        std::string error;
        bool ok = SlackService::listChannels(connection, channels, error);
        std::lock_guard<std::mutex> lock(channelMutex());
        ChannelList& list = channelLists()[connection.id];
        list.loading = false;
        list.loaded = ok;
        list.error = ok ? std::string() : error;
        list.channels = std::move(channels);
    }).detach();
}

} // namespace

// Kept next to the field, so the caller can leave room for it.
const char* const kChannelPickLabel = "pick";

// How wide the picker is, and how wide the text inside it may run. A popup
// sizes itself to its contents, so a line of prose inside one has no width to
// wrap against yet and ends up one character per line - every message in here
// has to name the wrap position itself.
constexpr float kPickerWidth = 320.0f;

static void pickerText(const std::string& text, ImVec4 color) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::PushTextWrapPos(kPickerWidth);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

bool slackChannelPicker(App& app, const std::string& connectionId, std::string& value,
                        const std::string& id) {
    bool changed = false;
    std::string popupId = "##channelpick" + id;
    Connection* connection = app.config().findConnection(connectionId);
    static std::string filter;

    if (ImGui::SmallButton((std::string(kChannelPickLabel) + popupId).c_str())) {
        filter.clear();
        if (connection) requestChannels(*connection, false);
        ImGui::OpenPopup(popupId.c_str());
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("List the channels of this workspace and pick one.");
    // Without a floor the popup is only as wide as its widest single widget,
    // which is what squeezed the text into a column.
    ImGui::SetNextWindowSizeConstraints(ImVec2(kPickerWidth + ImGui::GetStyle().WindowPadding.x * 2,
                                               0.0f),
                                        ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::BeginPopup(popupId.c_str())) return false;

    if (!connection) {
        pickerText("Pick the Slack workspace first - the channel list comes from it.", colorMuted());
        ImGui::EndPopup();
        return false;
    }

    ChannelList list;
    {
        std::lock_guard<std::mutex> lock(channelMutex());
        list = channelLists()[connection->id];
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    float refreshWidth = ImGui::CalcTextSize("refresh").x + style.FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(std::max(120.0f, kPickerWidth - refreshWidth - style.ItemSpacing.x));
    ImGui::InputTextWithHint("##channelfilter", "narrow the list", &filter);
    ImGui::SameLine();
    if (ImGui::SmallButton("refresh")) requestChannels(*connection, true);

    if (list.loading) {
        textMuted("asking Slack...");
    } else if (!list.error.empty()) {
        pickerText(list.error, colorDanger());
        pickerText("The channel can still be typed in by hand.", colorMuted());
    } else if (list.loaded && list.channels.empty()) {
        pickerText("This workspace has no channel the app can see.", colorMuted());
    }

    int visible = 0;
    for (const auto& channel : list.channels)
        if (filter.empty() || containsCI(channel.name, filter)) ++visible;

    if (visible > 0) {
        // An empty box 260 px tall under a one-line error read as a broken
        // list, so the child is only as tall as it has entries.
        float height = std::min(260.0f, ImGui::GetTextLineHeightWithSpacing() * visible + 8.0f);
        ImGui::BeginChild("##channellist", ImVec2(kPickerWidth, height));
        for (const auto& channel : list.channels) {
            if (!filter.empty() && !containsCI(channel.name, filter)) continue;
            // A private channel is the one case the app cannot talk its own way
            // into, so it is the one case worth a word of warning. The note is part
            // of the entry rather than text beside it, which a full-width
            // Selectable would draw underneath.
            std::string label = "#" + channel.name;
            if (channel.isPrivate)
                label += channel.isMember ? "  (private)" : "  (private - invite the bot)";
            label += "##" + channel.id;
            if (ImGui::Selectable(label.c_str())) {
                value = "#" + channel.name;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndChild();
    } else if (!list.channels.empty()) {
        textMuted("no channel matches that");
    }
    ImGui::EndPopup();
    return changed;
}

bool drawParamEditor(App& app, const ParamSpec& spec, std::map<std::string, std::string>& params,
                     const std::string& idPrefix, const std::string& ownerConnectionId) {
    bool changed = false;
    std::string& value = params[spec.key];
    std::string label = paramLabel(spec, idPrefix);

    switch (spec.type) {
        case ParamType::Text:
        case ParamType::Template: {
            changed = ImGui::InputText(label.c_str(), &value);
            if (spec.type == ParamType::Template && ImGui::IsItemHovered() && value.empty())
                ImGui::SetTooltip("Supports {{variables}} from the run context.");
            break;
        }
        case ParamType::SlackChannel: {
            // A node names its workspace itself; a connection's own default
            // channel belongs to the connection being edited.
            std::string connectionId = ownerConnectionId;
            auto named = params.find("connection");
            if (named != params.end() && !trim(named->second).empty()) connectionId = named->second;

            // The label is drawn to the right of the field, so the room it takes
            // has to be counted too: measuring against the field alone pushed the
            // pick button off the edge of the inspector, where it was clipped
            // away and the picker looked like it did not exist.
            const ImGuiStyle& style = ImGui::GetStyle();
            float pickWidth = ImGui::CalcTextSize(kChannelPickLabel).x + style.FramePadding.x * 2.0f;
            float labelWidth = ImGui::CalcTextSize(spec.label.c_str()).x + style.ItemInnerSpacing.x;
            float room = ImGui::GetContentRegionAvail().x - labelWidth - pickWidth -
                         style.ItemSpacing.x * 2.0f;
            ImGui::SetNextItemWidth(std::max(90.0f, room));
            changed = ImGui::InputText(label.c_str(), &value);
            ImGui::SameLine();
            if (slackChannelPicker(app, connectionId, value, idPrefix + spec.key)) changed = true;
            break;
        }
        case ParamType::Multiline:
        case ParamType::List: {
            float lines = spec.type == ParamType::List ? 3.0f : 5.0f;
            changed = ImGui::InputTextMultiline(
                label.c_str(), &value,
                ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * lines + 8.0f));
            break;
        }
        case ParamType::Password: {
            std::string key = idPrefix + spec.key;
            bool reveal = revealedFields().count(key) > 0 || startsWithCI(trim(value), "env:");
            ImGuiInputTextFlags flags = reveal ? 0 : ImGuiInputTextFlags_Password;
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 60.0f);
            changed = ImGui::InputText(label.c_str(), &value, flags);
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (ImGui::SmallButton((reveal ? "hide##" + key : "show##" + key).c_str())) {
                if (revealedFields().count(key)) revealedFields().erase(key);
                else revealedFields().insert(key);
            }
            break;
        }
        case ParamType::Int: {
            int number = 0;
            try {
                number = value.empty() ? 0 : std::stoi(trim(value));
            } catch (...) {
                number = 0;
            }
            if (ImGui::InputInt(label.c_str(), &number)) {
                value = std::to_string(std::max(0, number));
                changed = true;
            }
            break;
        }
        case ParamType::Bool: {
            bool flag = toLower(trim(value)) == "true" || value == "1";
            if (ImGui::Checkbox(label.c_str(), &flag)) {
                value = flag ? "true" : "false";
                changed = true;
            }
            break;
        }
        case ParamType::Enum: {
            int current = 0;
            for (size_t i = 0; i < spec.options.size(); ++i)
                if (equalsCI(spec.options[i], value)) current = (int)i;
            std::vector<const char*> items;
            for (const auto& option : spec.options) items.push_back(option.c_str());
            if (ImGui::Combo(label.c_str(), &current, items.data(), (int)items.size())) {
                value = spec.options[(size_t)current];
                changed = true;
            }
            break;
        }
        case ParamType::ConnectionRef: {
            std::vector<const Connection*> candidates;
            for (const auto& conn : app.config().connections) {
                bool matches = spec.refAnyAi ? isAiService(conn.kind) : conn.kind == spec.refKind;
                if (matches) candidates.push_back(&conn);
            }
            std::string currentName = "(none selected)";
            for (const auto* conn : candidates)
                if (conn->id == value) currentName = conn->name;

            if (ImGui::BeginCombo(label.c_str(), currentName.c_str())) {
                if (ImGui::Selectable("(none selected)", value.empty())) {
                    value.clear();
                    changed = true;
                }
                for (const auto* conn : candidates) {
                    std::string entry = conn->name + "  [" + serviceKindLabel(conn->kind) + "]";
                    if (ImGui::Selectable(entry.c_str(), conn->id == value)) {
                        value = conn->id;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            if (candidates.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
                ImGui::TextWrapped("No matching connection exists yet - add one in Connections.");
                ImGui::PopStyleColor();
            } else if (value.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
                ImGui::TextUnformatted("this node cannot run without a connection");
                ImGui::PopStyleColor();
            }
            break;
        }
        case ParamType::ChoiceList:
            break;   // handled by the designer, it edits FlowNode::choices
    }

    if (!spec.help.empty()) helpMarker(spec.help.c_str());
    return changed;
}

// ---------------------------------------------------------------- left panel
void drawProjectsPanel(App& app) {
    Config& cfg = app.config();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6, 6));
    if (ImGui::Button("+ Project", ImVec2(-FLT_MIN, 0))) {
        Project project;
        project.id = newId("proj");
        project.name = "New project";
        cfg.projects.push_back(project);
        app.selectProject(project.id);
        app.markDirty();
    }

    ImGui::BeginChild("##tree", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.52f), true);
    std::string projectToDelete, flowToDelete;
    for (auto& project : cfg.projects) {
        ImGui::PushID(project.id.c_str());
        bool selected = project.id == app.selectedProjectId;
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth;
        if (selected) flags |= ImGuiTreeNodeFlags_Selected | ImGuiTreeNodeFlags_DefaultOpen;

        bool running = app.engine().watchingProject(project.id);
        std::string projectLabel = project.name + (running ? "  [running]" : "");
        bool open = ImGui::TreeNodeEx("##project", flags, "%s", projectLabel.c_str());
        if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) app.selectProject(project.id);
        if (ImGui::BeginPopupContextItem("##projectctx")) {
            if (ImGui::MenuItem("Add workflow")) {
                Flow flow;
                flow.id = newId("flow");
                flow.name = "New workflow";
                project.flows.push_back(flow);
                app.selectProject(project.id);
                app.selectFlow(flow.id);
                app.markDirty();
            }
            if (ImGui::MenuItem("Duplicate project")) {
                Project copy = project;
                copy.id = newId("proj");
                copy.name = project.name + " (copy)";
                for (auto& flow : copy.flows) flow.id = newId("flow");
                cfg.projects.push_back(copy);
                app.markDirty();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Delete project")) projectToDelete = project.id;
            ImGui::EndPopup();
        }

        if (open) {
            for (auto& flow : project.flows) {
                ImGui::PushID(flow.id.c_str());
                bool flowSelected = selected && flow.id == app.selectedFlowId;
                std::string label = flow.name;
                if (!flow.enabled) label += "  (disabled)";
                if (ImGui::Selectable(label.c_str(), flowSelected)) {
                    app.selectProject(project.id);
                    app.selectFlow(flow.id);
                }
                if (ImGui::BeginPopupContextItem("##flowctx")) {
                    if (ImGui::MenuItem(flow.enabled ? "Disable workflow" : "Enable workflow")) {
                        flow.enabled = !flow.enabled;
                        app.markDirty();
                    }
                    if (ImGui::MenuItem("Duplicate workflow")) {
                        Flow copy = flow;
                        copy.id = newId("flow");
                        copy.name = flow.name + " (copy)";
                        project.flows.push_back(copy);
                        app.markDirty();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Delete workflow")) flowToDelete = flow.id;
                    ImGui::EndPopup();
                }
                ImGui::SameLine(ImGui::GetContentRegionMax().x - 58.0f);
                ImGui::TextDisabled("%zu nodes", flow.nodes.size());
                ImGui::PopID();
            }
            if (ImGui::SmallButton("+ workflow")) {
                Flow flow;
                flow.id = newId("flow");
                flow.name = "New workflow";
                project.flows.push_back(flow);
                app.selectProject(project.id);
                app.selectFlow(flow.id);
                app.markDirty();
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();

    if (!projectToDelete.empty()) {
        cfg.projects.erase(std::remove_if(cfg.projects.begin(), cfg.projects.end(),
                                          [&](const Project& p) { return p.id == projectToDelete; }),
                           cfg.projects.end());
        app.selectProject(cfg.projects.empty() ? std::string() : cfg.projects.front().id);
        app.markDirty();
    }
    if (!flowToDelete.empty()) {
        if (Project* project = app.selectedProject()) {
            project->flows.erase(std::remove_if(project->flows.begin(), project->flows.end(),
                                                [&](const Flow& f) { return f.id == flowToDelete; }),
                                 project->flows.end());
            app.selectFlow(project->flows.empty() ? std::string() : project->flows.front().id);
            app.markDirty();
        }
    }

    // ---- selected project settings -------------------------------------
    Project* project = app.selectedProject();
    ImGui::BeginChild("##projectsettings", ImVec2(0, 0), true);
    if (!project) {
        textWrappedMuted("Create a project to get started. A project owns the workflows for one "
                         "client or one SLA contract.");
        ImGui::EndChild();
        ImGui::PopStyleVar();
        return;
    }

    sectionHeader("Project");
    bool projectRunning = app.engine().watchingProject(project->id);
    if (projectRunning) {
        ImGui::PushStyleColor(ImGuiCol_Button, colorDanger());
        if (ImGui::Button("Pause this project", ImVec2(-FLT_MIN, 0))) {
            app.engine().stopProject(project->id);
            app.setStatus(project->name + " paused; other projects keep running");
        }
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, colorSuccess());
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.1f, 0.12f, 0.14f, 1.0f));
        if (ImGui::Button("Run this project", ImVec2(-FLT_MIN, 0)))
            requestStartWatchingProject(app, project->id);
        ImGui::PopStyleColor(2);
    }
    textWrappedMuted(projectRunning ? "Its enabled workflows are running alongside the other projects."
                                    : "Paused. Its workflows can still be edited and tested.");
    ImGui::PushItemWidth(-FLT_MIN);
    fieldLabel("Name");
    if (ImGui::InputText("##projname", &project->name)) app.markDirty();
    fieldLabel("Notes");
    if (ImGui::InputTextMultiline("##projdesc", &project->description,
                                  ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 2.5f)))
        app.markDirty();

    if (Flow* flow = app.selectedFlow()) {
        sectionHeader("Workflow");
        fieldLabel("Name");
        if (ImGui::InputText("##flowname", &flow->name)) app.markDirty();
        if (ImGui::Checkbox("##flowenabled", &flow->enabled)) app.markDirty();
        ImGui::SameLine();
        ImGui::TextWrapped("Enabled when this project is running");
    }

    sectionHeader("Tell me when something breaks");
    if (ImGui::Checkbox("##alertenabled", &project->alert.enabled)) app.markDirty();
    ImGui::SameLine();
    ImGui::TextWrapped("Send an alert on every failure");
    if (project->alert.enabled) {
        // Both Slack and e-mail are valid alert channels, so offer them together.
        std::string current = "(none selected)";
        for (const auto& conn : app.config().connections)
            if (conn.id == project->alert.connectionId) current = conn.name;
        fieldLabel("Channel");
        if (ImGui::BeginCombo("##alertconn", current.c_str())) {
            for (const auto& conn : app.config().connections) {
                if (conn.kind != ServiceKind::Slack && conn.kind != ServiceKind::Email) continue;
                std::string entry = conn.name + "  [" + serviceKindLabel(conn.kind) + "]";
                if (ImGui::Selectable(entry.c_str(), conn.id == project->alert.connectionId)) {
                    project->alert.connectionId = conn.id;
                    app.markDirty();
                }
            }
            ImGui::EndCombo();
        }
        fieldLabel("Channel or address");
        const Connection* alertConn = app.config().findConnection(project->alert.connectionId);
        bool slackAlert = alertConn && alertConn->kind == ServiceKind::Slack;
        if (slackAlert)
            ImGui::PushItemWidth(std::max(90.0f, ImGui::GetContentRegionAvail().x - 56.0f));
        if (ImGui::InputText("##alerttarget", &project->alert.target)) app.markDirty();
        if (slackAlert) {
            ImGui::PopItemWidth();
            ImGui::SameLine();
            if (slackChannelPicker(app, project->alert.connectionId, project->alert.target, "alert"))
                app.markDirty();
        }
        textWrappedMuted("For Slack: #channel or a user id. For e-mail: the address to notify.");

        if (ImGui::Button("Send a test alert")) {
            app.engine().sendTestAlert(project->id);
            app.setStatus("test alert queued - watch the activity log");
        }
    } else {
        textWrappedMuted("Without an alert channel a failure is only visible inside this window.");
    }
    ImGui::PopItemWidth();
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

// ------------------------------------------------------------------ log view
void drawLogView(App& app) {
    static uint64_t lastRevision = 0;
    static std::string filter;
    static bool showDebug = false;

    ImGui::BeginChild("##logtools", ImVec2(0, ImGui::GetFrameHeight() + 16.0f));
    ImGui::SetNextItemWidth(320.0f);
    ImGui::InputTextWithHint("##logfilter", "filter...", &filter);
    ImGui::SameLine();
    ImGui::Checkbox("Show debug lines", &showDebug);
    ImGui::SameLine();
    ImGui::Checkbox("Follow", &app.logAutoScroll);
    ImGui::SameLine();
    if (ImGui::Button("Clear")) Log::instance().clear();
    ImGui::SameLine();
    ImGui::TextDisabled("the same lines are printed to stderr");
    ImGui::EndChild();

    ImGui::BeginChild("##logbody", ImVec2(0, 0), true, ImGuiWindowFlags_HorizontalScrollbar);
    std::vector<LogEntry> entries = Log::instance().snapshot();
    for (const auto& entry : entries) {
        if (!showDebug && entry.level == LogLevel::Debug) continue;
        if (!filter.empty() && !containsCI(entry.message, filter) && !containsCI(entry.source, filter))
            continue;
        ImVec4 color = colorMuted();
        if (entry.level == LogLevel::Error) color = colorDanger();
        else if (entry.level == LogLevel::Warn) color = colorWarning();
        else if (entry.level == LogLevel::Info) color = ImGui::GetStyleColorVec4(ImGuiCol_Text);

        ImGui::TextDisabled("%s", entry.time.c_str());
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::Text("%-6s %-12s %s", toString(entry.level), entry.source.c_str(),
                    entry.message.c_str());
        ImGui::PopStyleColor();
    }
    uint64_t revision = Log::instance().revision();
    if (app.logAutoScroll && revision != lastRevision) {
        ImGui::SetScrollHereY(1.0f);
        lastRevision = revision;
    }
    ImGui::EndChild();
}

} // namespace sb
