#include "ui/app.h"

#include <algorithm>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "core/http.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/strutil.h"
#include "core/version.h"
#include "model/nodespec.h"
#include "ui/theme.h"

namespace sb {
namespace {

constexpr const char* kSrc = "ui";

struct DangerousSummary {
    std::vector<std::string> lines;
    int triggerCount = 0;
};

DangerousSummary summariseSideEffects(const Config& cfg,
                                      const std::vector<std::string>& projectIds = {}) {
    DangerousSummary out;
    for (const auto& project : cfg.projects) {
        if (!projectIds.empty() &&
            std::find(projectIds.begin(), projectIds.end(), project.id) == projectIds.end())
            continue;
        for (const auto& flow : project.flows) {
            if (!flow.enabled) continue;
            for (const auto& node : flow.nodes) {
                const NodeSpec* spec = findNodeSpec(node.type);
                if (!spec) continue;
                if (spec->category == NodeCategory::Trigger) ++out.triggerCount;
                if (spec->dangerous)
                    out.lines.push_back(project.name + " / " + flow.name + ": " + node.title);
            }
        }
    }
    return out;
}

} // namespace

App::App() = default;
App::~App() = default;

void App::init() {
    std::string error;
    if (config_.load(error)) {
        SB_LOG_INFO(kSrc, "configuration loaded from " + configFile());
    } else {
        SB_LOG_INFO(kSrc, "starting with a fresh configuration (" + error + ")");
        // A first run should show the three connections the example actually
        // uses. Six half-empty ones, four of which nobody will ever fill in,
        // only make the screen look like homework.
        for (ServiceKind kind : {ServiceKind::Email, ServiceKind::Slack, ServiceKind::ClaudeCli}) {
            Connection conn;
            conn.id = newId("conn");
            conn.kind = kind;
            conn.name = serviceKindLabel(kind);
            for (const auto& spec : connectionParams(kind)) conn.params[spec.key] = spec.def;
            config_.connections.push_back(std::move(conn));
        }
        config_.projects.push_back(makeSampleProject(config_));
        dirty = true;
    }
    undoBaseline_ = config_;
    applyTheme(config_.settings);

    if (!config_.projects.empty()) {
        selectedProjectId = config_.projects.front().id;
        if (!config_.projects.front().flows.empty())
            selectedFlowId = config_.projects.front().flows.front().id;
    }
    if (!config_.connections.empty()) selectedConnectionId = config_.connections.front().id;

    engine_.setConfig(config_);
    if (!curlAvailable())
        setStatus("curl was not found on PATH - e-mail, Slack and HTTP nodes will not work", true);
    if (config_.settings.autoStartWatch) {
        engine_.start();
        view = View::Watch;
    }
    if (config_.settings.checkForUpdatesOnStart && curlAvailable()) updater_.checkNow();
}

void App::shutdown() {
    updater_.shutdown();
    engine_.stop();
    if (dirty) {
        std::string error;
        if (!config_.save(error)) SB_LOG_ERROR(kSrc, "could not save the configuration: " + error);
    }
}

bool App::wantsFastRefresh() const {
    if (view == View::Watch) return true;
    EngineStats stats = engine_.stats();
    return stats.activeRuns > 0;
}

void App::markDirty() {
    pushUndo();
    dirty = true;
    engine_.setConfig(config_);
}

void App::pushUndo() {
    // markDirty runs after the change, so the baseline is the state as it was
    // before it. Typing calls markDirty on every keystroke - those collapse
    // into one step instead of forty.
    double now = monoNow();
    if (now - lastUndoPush_ > 0.8) {
        undoStack_.push_back(undoBaseline_);
        if (undoStack_.size() > 40) undoStack_.erase(undoStack_.begin());
    }
    lastUndoPush_ = now;
    undoBaseline_ = config_;
}

void App::undo() {
    if (undoStack_.empty()) {
        setStatus("there is nothing left to undo");
        return;
    }
    config_ = undoStack_.back();
    undoStack_.pop_back();
    undoBaseline_ = config_;
    lastUndoPush_ = 0.0;

    // The selection may point at a project, flow or node that is back to not
    // existing.
    if (!config_.findProject(selectedProjectId))
        selectedProjectId = config_.projects.empty() ? std::string() : config_.projects.front().id;
    selectedNodeId = 0;
    canvasNeedsLayout = true;
    dirty = true;
    engine_.setConfig(config_);
    applyTheme(config_.settings);
    setStatus(undoStack_.empty() ? "undone - that was the last step"
                                 : "undone - Ctrl+Z again to go further back");
}

void App::restoreBackup(const std::string& path) {
    Config loaded;
    std::string error;
    if (!sb::loadBackup(path, loaded, error)) {
        setStatus("could not restore that version: " + error, true);
        return;
    }
    undoStack_.push_back(config_);
    lastUndoPush_ = monoNow();
    config_ = loaded;
    undoBaseline_ = config_;
    selectedNodeId = 0;
    canvasNeedsLayout = true;
    if (!config_.findProject(selectedProjectId))
        selectedProjectId = config_.projects.empty() ? std::string() : config_.projects.front().id;
    dirty = true;
    engine_.setConfig(config_);
    applyTheme(config_.settings);
    setStatus("restored - nothing is written to disk until you save");
}

bool App::takeAttentionRequest() {
    bool wanted = attentionWanted_;
    attentionWanted_ = false;
    return wanted;
}

void App::saveNow() {
    std::string error;
    if (config_.save(error)) {
        dirty = false;
        lastSaveTime = monoNow();
        setStatus("saved to " + configFile());
    } else {
        setStatus("could not save: " + error, true);
    }
    engine_.setConfig(config_);
}

void App::reloadFromDisk() {
    std::string error;
    Config loaded;
    if (!loaded.load(error)) {
        setStatus("could not reload: " + error, true);
        return;
    }
    config_ = loaded;
    selectedNodeId = 0;
    canvasNeedsLayout = true;
    if (!config_.projects.empty() && !config_.findProject(selectedProjectId))
        selectedProjectId = config_.projects.front().id;
    engine_.setConfig(config_);
    applyTheme(config_.settings);
    dirty = false;
    setStatus("configuration reloaded from disk");
}

void App::setStatus(const std::string& text, bool isError) {
    status = text;
    statusIsError = isError;
    statusUntil = monoNow() + (isError ? 20.0 : 6.0);
    if (isError) SB_LOG_WARN(kSrc, text);
}

Project* App::selectedProject() { return config_.findProject(selectedProjectId); }

Flow* App::selectedFlow() {
    Project* project = selectedProject();
    if (!project) return nullptr;
    Flow* flow = project->findFlow(selectedFlowId);
    if (!flow && !project->flows.empty()) {
        flow = &project->flows.front();
        selectedFlowId = flow->id;
    }
    return flow;
}

FlowNode* App::selectedNode() {
    Flow* flow = selectedFlow();
    if (!flow || selectedNodeId == 0) return nullptr;
    return flow->findNode(selectedNodeId);
}

void App::selectProject(const std::string& projectId) {
    selectedProjectId = projectId;
    selectedNodeId = 0;
    canvasNeedsLayout = true;
    Project* project = selectedProject();
    selectedFlowId = (project && !project->flows.empty()) ? project->flows.front().id : std::string();
}

void App::selectFlow(const std::string& flowId) {
    selectedFlowId = flowId;
    selectedNodeId = 0;
    canvasNeedsLayout = true;
}

// ------------------------------------------------------------------ chrome
void App::draw() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                     ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar(3);

    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) saveNow();
    // Text fields have their own Ctrl+Z; only take it when none is being edited.
    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) undo();

    // A new problem while the window is minimised or behind something is worth
    // a blink in the taskbar - main.cpp does the blinking.
    size_t problemCount = engine_.problems().size();
    if (problemCount > lastProblemCount_) attentionWanted_ = true;
    lastProblemCount_ = problemCount;

    drawSidebar();
    ImGui::SameLine(0.0f, 0.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 0));
    ImGui::BeginChild("##workspace", ImVec2(0, 0), false, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar();
    drawPageHeader();
    if (view != View::Settings && view != View::Log) drawSetupChecklist();
    drawProblemBanner();

    ImVec2 avail = ImGui::GetContentRegionAvail();
    float statusHeight = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2.0f + 10.0f;
    ImGui::BeginChild("##content", ImVec2(avail.x, avail.y - statusHeight));
    switch (view) {
        case View::Design:      drawDesignView(*this); break;
        case View::Watch:       drawMonitorView(*this); break;
        case View::Connections: drawConnectionsView(*this); break;
        case View::Log:         drawLogView(*this); break;
        case View::Settings:    drawSettingsView(); break;
    }
    ImGui::EndChild();

    drawStatusBar();
    ImGui::EndChild();
    drawStartWatchModal();
    ImGui::End();
}

void App::drawSidebar() {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_ChildBg));
    ImGui::BeginChild("##sidebar", ImVec2(236.0f, 0), false, ImGuiWindowFlags_NoScrollbar);
    ImGui::SetCursorPos(ImVec2(14.0f, 16.0f));
    ImGui::BeginChild("##sidebarinner", ImVec2(208.0f, -16.0f), false,
                      ImGuiWindowFlags_NoScrollbar);

    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImVec2 logo = ImGui::GetCursorScreenPos();
    ImU32 accent = ImGui::ColorConvertFloat4ToU32(colorAccent());
    ImU32 accentEdge = ImGui::ColorConvertFloat4ToU32(
        mixColor(colorAccent(), ImVec4(1, 1, 1, 1), 0.24f));
    draw->PathLineTo(ImVec2(logo.x + 17, logo.y + 1));
    draw->PathBezierCubicCurveTo(ImVec2(logo.x + 22, logo.y + 4),
                                 ImVec2(logo.x + 27, logo.y + 6),
                                 ImVec2(logo.x + 31, logo.y + 7));
    draw->PathLineTo(ImVec2(logo.x + 30, logo.y + 20));
    draw->PathBezierCubicCurveTo(ImVec2(logo.x + 29, logo.y + 27),
                                 ImVec2(logo.x + 22, logo.y + 31),
                                 ImVec2(logo.x + 17, logo.y + 34));
    draw->PathBezierCubicCurveTo(ImVec2(logo.x + 12, logo.y + 31),
                                 ImVec2(logo.x + 5, logo.y + 27),
                                 ImVec2(logo.x + 4, logo.y + 20));
    draw->PathLineTo(ImVec2(logo.x + 3, logo.y + 7));
    draw->PathBezierCubicCurveTo(ImVec2(logo.x + 8, logo.y + 6),
                                 ImVec2(logo.x + 12, logo.y + 4),
                                 ImVec2(logo.x + 17, logo.y + 1));
    draw->PathFillConvex(accent);
    const ImVec2 check[] = {
        ImVec2(logo.x + 10, logo.y + 17),
        ImVec2(logo.x + 15, logo.y + 22),
        ImVec2(logo.x + 24, logo.y + 12),
    };
    draw->AddPolyline(check, 3, accentEdge, ImDrawFlags_None, 3.0f);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 44.0f);
    ImGui::TextUnformatted("SLA Buddy");
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 44.0f);
    ImGui::TextDisabled("v%s", currentVersion());
    ImGui::Dummy(ImVec2(0, 22));

    struct Entry { View target; const char* label; const char* tooltip; };
    const Entry entries[] = {
        {View::Watch, "Overview", "Live health, runs and incidents"},
        {View::Design, "Workflows", "Build projects and automation flows"},
        {View::Connections, "Connections", "Mail, Slack, databases and AI"},
        {View::Log, "Activity", "Technical activity and service calls"},
    };

    for (const auto& entry : entries) {
        const bool active = view == entry.target;
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Header, mixColor(colorAccent(), colorWindowBackground(), 0.28f));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered,
                                  mixColor(colorAccent(), colorWindowBackground(), 0.18f));
            ImGui::PushStyleColor(ImGuiCol_Text, colorOnAccent());
        }
        if (ImGui::Selectable(entry.label, active, ImGuiSelectableFlags_None, ImVec2(0, 38.0f)))
            view = entry.target;
        if (active) ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", entry.tooltip);
    }

    ImGui::Dummy(ImVec2(0, 12));
    ImGui::TextDisabled("CURRENT PROJECT");
    ImGui::SetNextItemWidth(-FLT_MIN);
    std::string currentProject = selectedProject() ? selectedProject()->name : "No project";
    if (ImGui::BeginCombo("##currentproject", currentProject.c_str())) {
        for (const auto& project : config_.projects) {
            bool selected = project.id == selectedProjectId;
            if (ImGui::Selectable(project.name.c_str(), selected)) selectProject(project.id);
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::Separator();
        if (ImGui::Selectable("+ New project")) {
            Project project;
            project.id = newId("proj");
            project.name = "New project";
            config_.projects.push_back(project);
            selectProject(project.id);
            markDirty();
            view = View::Design;
        }
        ImGui::EndCombo();
    }

    float footerHeight = ImGui::GetFrameHeight() * 3.0f + 100.0f;
    ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY() + 16.0f,
                                  ImGui::GetWindowHeight() - footerHeight));
    ImGui::Separator();
    UpdateSnapshot update = updater_.snapshot();
    const bool updateReady = update.state == UpdateState::Available ||
                             update.state == UpdateState::ReadyToInstall;
    std::string settingsLabel = updateReady ? "Settings  -  update ready" : "Settings";
    if (ImGui::Selectable(settingsLabel.c_str(), view == View::Settings, ImGuiSelectableFlags_None,
                          ImVec2(0, 38.0f)))
        view = View::Settings;
    if (ImGui::Selectable("More actions", false, ImGuiSelectableFlags_None, ImVec2(0, 38.0f)))
        ImGui::OpenPopup("##appmenu");
    if (ImGui::BeginPopup("##appmenu")) {
        drawAppMenu();
        ImGui::EndPopup();
    }

    EngineStats stats = engine_.stats();
    bool watching = stats.watching;
    ImGui::Dummy(ImVec2(0, 4));
    heartbeat(watching ? (stats.runsFailed > 0 ? colorWarning() : colorSuccess()) : colorMuted(),
              watching ? ImGui::GetTime() * 0.8 : 0.0);
    ImGui::SameLine();
    ImGui::TextUnformatted(watching ? "Watching" : "Paused");
    ImGui::SameLine();
    ImGui::TextDisabled("%d active", stats.activeRuns);
    if (watching) {
        ImGui::PushStyleColor(ImGuiCol_Button, colorDanger());
        if (ImGui::Button("Stop watching", ImVec2(-FLT_MIN, 0))) {
            engine_.stop();
            setStatus("watching stopped");
        }
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, colorAccent());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              mixColor(colorAccent(), ImVec4(1, 1, 1, 1), 0.10f));
        ImGui::PushStyleColor(ImGuiCol_Text, colorOnAccent());
        if (ImGui::Button("Start watching", ImVec2(-FLT_MIN, 0))) requestStartWatching(*this);
        ImGui::PopStyleColor(3);
    }
    ImGui::EndChild();
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

void App::drawPageHeader() {
    struct Copy { const char* title; const char* subtitle; };
    Copy copy{"Workflows", "Build the logic once, then let it run in the background."};
    switch (view) {
        case View::Watch: copy = {"Overview", "See what is running, what finished and what needs attention."}; break;
        case View::Connections: copy = {"Connections", "Keep external services ready and test them in one place."}; break;
        case View::Log: copy = {"Activity", "Detailed service events for troubleshooting."}; break;
        case View::Settings: copy = {"Settings", "Make the workspace feel like yours."}; break;
        case View::Design: break;
    }

    ImGui::BeginChild("##pageheader", ImVec2(0, 82.0f), false);
    ImGui::SetCursorPosY(16.0f);
    bigText(copy.title, ImGui::GetStyleColorVec4(ImGuiCol_Text), 1.35f);
    ImGui::TextDisabled("%s", copy.subtitle);

    float controls = view == View::Settings ? 78.0f : 210.0f;
    ImGui::SetCursorPos(ImVec2(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - controls),
                              25.0f));
    if (view != View::Settings) {
        if (ImGui::Checkbox("Dry run", &config_.settings.dryRun)) markDirty();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Run the complete logic without sending or changing anything outside the app.");
        ImGui::SameLine();
    }
    if (ImGui::Button("More")) ImGui::OpenPopup("##headermenu");
    if (ImGui::BeginPopup("##headermenu")) {
        drawAppMenu();
        ImGui::EndPopup();
    }
    ImGui::EndChild();
}

void App::drawAppMenu() {
    if (ImGui::MenuItem("Undo last change", "Ctrl+Z", false, canUndo())) undo();
    if (ImGui::MenuItem("Save", "Ctrl+S")) saveNow();
    if (ImGui::MenuItem("Reload from disk")) reloadFromDisk();
    if (ImGui::BeginMenu("Restore a saved version")) {
        std::vector<ConfigBackup> backups = configBackups();
        if (backups.empty()) ImGui::TextDisabled("no earlier version yet");
        for (const auto& backup : backups)
            if (ImGui::MenuItem(backup.label.c_str())) restoreBackup(backup.path);
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::BeginMenu("New from template")) {
        for (const auto& tpl : projectTemplates()) {
            if (ImGui::MenuItem(tpl.name.c_str())) {
                Project project = makeTemplateProject(tpl.id, config_);
                config_.projects.push_back(project);
                selectProject(project.id);
                markDirty();
                view = View::Design;
                setStatus("template added - review the marked fields before enabling it");
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nNeeds %s.", tpl.description.c_str(),
                                                           tpl.needs.c_str());
        }
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("New blank project")) {
        Project project;
        project.id = newId("proj");
        project.name = "New project";
        config_.projects.push_back(project);
        selectProject(project.id);
        markDirty();
        view = View::Design;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Open configuration folder")) openInFileManager(configDir());
    if (ImGui::MenuItem("Quit SLA Buddy")) quit_ = true;
}

void App::drawSettingsView() {
    Settings& settings = config_.settings;
    const float fullWidth = ImGui::GetContentRegionAvail().x;
    const float contentWidth = std::min(960.0f, fullWidth - 24.0f);
    ImGui::SetCursorPosX(std::max(12.0f, (fullWidth - contentWidth) * 0.5f));
    ImGui::BeginChild("##settingsbody", ImVec2(contentWidth, 0), false);

    sectionHeader("APPEARANCE");
    ImGui::TextUnformatted("Theme");
    ImGui::TextDisabled("Start with a preset or tune every important colour yourself.");
    ImGui::Dummy(ImVec2(0, 6));

    struct Preset { const char* id; const char* label; ImVec4 color; };
    const Preset presets[] = {
        {"midnight", "Midnight", ImVec4(0.49f, 0.42f, 0.95f, 1)},
        {"graphite", "Graphite", ImVec4(0.35f, 0.65f, 1.00f, 1)},
        {"light", "Daylight", ImVec4(0.36f, 0.30f, 0.84f, 1)},
        {"custom", settings.customThemeName.c_str(),
         themeColorFromHex(settings.themeAccent, colorAccent())},
    };

    bool appearanceChanged = false;
    const float cardWidth = (ImGui::GetContentRegionAvail().x -
                             ImGui::GetStyle().ItemSpacing.x * 3.0f) / 4.0f;
    for (int i = 0; i < 4; ++i) {
        ImGui::PushID(presets[i].id);
        bool selected = settings.themePreset == presets[i].id;
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, mixColor(presets[i].color, colorWindowBackground(), 0.28f));
            ImGui::PushStyleColor(ImGuiCol_Border, presets[i].color);
            ImGui::PushStyleColor(ImGuiCol_Text, colorOnAccent());
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        }
        std::string label = std::string(selected ? "Selected\n" : "") + presets[i].label;
        if (ImGui::Button(label.c_str(), ImVec2(cardWidth, 58.0f))) {
            settings.themePreset = presets[i].id;
            appearanceChanged = true;
        }
        if (selected) {
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
        }
        ImGui::PopID();
        if (i != 3) ImGui::SameLine();
    }

    if (settings.themePreset == "custom") {
        ImGui::Dummy(ImVec2(0, 10));
        ImGui::PushStyleColor(ImGuiCol_ChildBg,
                              mixColor(ImGui::GetStyleColorVec4(ImGuiCol_ChildBg),
                                       colorAccent(), 0.06f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 14));
        ImGui::BeginChild("##customtheme", ImVec2(0, 210.0f), true);
        ImGui::PopStyleVar();
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::InputText("Theme name", &settings.customThemeName)) appearanceChanged = true;
        ImGui::TextDisabled("Click a colour swatch to open the picker.");

        ImVec4 accent = themeColorFromHex(settings.themeAccent, colorAccent());
        ImVec4 background = themeColorFromHex(settings.themeBackground, colorWindowBackground());
        ImVec4 surface = themeColorFromHex(settings.themeSurface,
                                           ImGui::GetStyleColorVec4(ImGuiCol_ChildBg));
        ImVec4 text = themeColorFromHex(settings.themeText,
                                        ImGui::GetStyleColorVec4(ImGuiCol_Text));
        ImGuiColorEditFlags flags = ImGuiColorEditFlags_NoAlpha | ImGuiColorEditFlags_NoInputs |
                                    ImGuiColorEditFlags_PickerHueWheel;
        if (ImGui::ColorEdit3("Accent", &accent.x, flags)) {
            settings.themeAccent = themeColorToHex(accent);
            appearanceChanged = true;
        }
        if (ImGui::ColorEdit3("Background", &background.x, flags)) {
            settings.themeBackground = themeColorToHex(background);
            appearanceChanged = true;
        }
        if (ImGui::ColorEdit3("Cards and panels", &surface.x, flags)) {
            settings.themeSurface = themeColorToHex(surface);
            appearanceChanged = true;
        }
        if (ImGui::ColorEdit3("Text", &text.x, flags)) {
            settings.themeText = themeColorToHex(text);
            appearanceChanged = true;
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }

    ImGui::Dummy(ImVec2(0, 12));
    ImGui::TextUnformatted("Comfort");
    ImGui::TextDisabled("Adjust spacing and size without changing your workflows.");
    bool compact = settings.compactUi;
    if (ImGui::Checkbox("Compact spacing", &compact)) {
        settings.compactUi = compact;
        appearanceChanged = true;
    }
    ImGui::SetNextItemWidth(300.0f);
    if (ImGui::SliderFloat("Interface scale", &settings.uiScale, 0.85f, 1.25f, "%.2fx",
                           ImGuiSliderFlags_None)) {
        appearanceChanged = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%.0f%%", settings.uiScale * 100.0f);
    ImGui::SetNextItemWidth(300.0f);
    if (ImGui::SliderFloat("Corner rounding", &settings.uiRounding, 0.0f, 16.0f, "%.0f px"))
        appearanceChanged = true;

    if (appearanceChanged) {
        applyTheme(settings);
        markDirty();
    }

    ImGui::Dummy(ImVec2(0, 20));
    sectionHeader("UPDATES");
    UpdateSnapshot update = updater_.snapshot();
    ImGui::Text("Installed version: %s", update.currentVersion.c_str());
    ImGui::SameLine();
    ImVec4 updateColor = colorMuted();
    if (update.state == UpdateState::Available || update.state == UpdateState::ReadyToInstall)
        updateColor = colorAccent();
    else if (update.state == UpdateState::UpToDate)
        updateColor = colorSuccess();
    else if (update.state == UpdateState::Error)
        updateColor = colorWarning();
    badge(updateStateLabel(update.state), updateColor);
    if (!update.message.empty()) textWrappedMuted(update.message);
    if (!update.latestVersion.empty() && update.latestVersion != update.currentVersion) {
        ImGui::TextDisabled("Latest release: v%s", update.latestVersion.c_str());
    }
    if (!update.releaseNotes.empty() &&
        (update.state == UpdateState::Available || update.state == UpdateState::ReadyToInstall)) {
        std::string notes = replaceAll(update.releaseNotes, "\r", "");
        notes = replaceAll(notes, "\n", "  ");
        textWrappedMuted(truncate(notes, 360));
    }

    const bool checking = update.state == UpdateState::Checking ||
                          update.state == UpdateState::Downloading ||
                          update.state == UpdateState::Installing;
    if (checking) ImGui::BeginDisabled();
    if (ImGui::Button("Check now")) updater_.checkNow();
    if (checking) ImGui::EndDisabled();
    if (update.state == UpdateState::Available) {
        ImGui::SameLine();
        if (ImGui::Button("Download update")) updater_.download();
    }
    if (update.state == UpdateState::ReadyToInstall) {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, colorAccent());
        ImGui::PushStyleColor(ImGuiCol_Text, colorOnAccent());
        if (ImGui::Button("Install and restart")) {
            std::string error;
            if (updater_.installAndRestart(error)) quit_ = true;
            else setStatus(error, true);
        }
        ImGui::PopStyleColor(2);
    }
    if (!update.releaseUrl.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Release notes")) openUrl(update.releaseUrl);
    }
    if (ImGui::Checkbox("Check automatically when SLA Buddy opens",
                        &settings.checkForUpdatesOnStart))
        markDirty();
    ImGui::TextDisabled("Updates are downloaded and installed only when you ask.");

    ImGui::Dummy(ImVec2(0, 20));
    sectionHeader("BEHAVIOUR");
    if (ImGui::Checkbox("Start watching when SLA Buddy opens", &settings.autoStartWatch))
        markDirty();
    if (ImGui::Checkbox("Confirm before workflows can act outside the app",
                        &settings.confirmDangerousNodes))
        markDirty();
    if (ImGui::Checkbox("Dry run by default", &settings.dryRun)) markDirty();

    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::InputInt("Default polling interval (seconds)", &settings.defaultPollSeconds)) {
        settings.defaultPollSeconds = std::max(5, settings.defaultPollSeconds);
        markDirty();
    }
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::InputInt("Runs kept in history", &settings.maxRunHistory)) {
        settings.maxRunHistory = std::clamp(settings.maxRunHistory, 20, 5000);
        markDirty();
    }

    ImGui::Dummy(ImVec2(0, 20));
    sectionHeader("ONBOARDING");
    if (settings.hideSetupChecklist) {
        ImGui::TextDisabled("The setup checklist is hidden.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Show it again")) {
            settings.hideSetupChecklist = false;
            markDirty();
        }
    } else {
        ImGui::TextDisabled("The setup checklist stays visible until the workspace is ready.");
    }

    ImGui::EndChild();
}

// ------------------------------------------------------------- first steps
namespace {

struct SetupStep {
    std::string label;
    std::string hint;
    bool done = false;
    View jumpTo = View::Connections;
};

bool anyInboxConfigured(const Config& cfg) {
    for (const auto& conn : cfg.connections) {
        if (conn.kind == ServiceKind::Email && !trim(conn.param("imap_user")).empty()) return true;
        if (conn.kind == ServiceKind::Slack && !trim(conn.param("bot_token")).empty()) return true;
    }
    return false;
}

int nodesWithoutService(const Config& cfg) {
    int missing = 0;
    for (const auto& project : cfg.projects)
        for (const auto& flow : project.flows)
            for (const auto& node : flow.nodes) {
                const NodeSpec* spec = findNodeSpec(node.type);
                if (!spec) continue;
                for (const auto& param : spec->params) {
                    if (param.type != ParamType::ConnectionRef) continue;
                    std::string id = node.param(param.key);
                    if (id.empty() || !cfg.findConnection(id)) ++missing;
                }
            }
    return missing;
}

bool anyAlertConfigured(const Config& cfg) {
    for (const auto& project : cfg.projects)
        if (project.alert.enabled && !project.alert.connectionId.empty() &&
            !trim(project.alert.target).empty())
            return true;
    return false;
}

std::vector<SetupStep> setupSteps(const Config& cfg, const EngineStats& stats) {
    int missing = nodesWithoutService(cfg);
    return {
        {"Fill in a mailbox or a Slack bot",
         "Connections: your address and an app password, then press 'Test this connection'.",
         anyInboxConfigured(cfg), View::Connections},
        {"Point every node at a service",
         missing == 0 ? "" : "still without a service: " + countOf(missing, "node") + ".",
         missing == 0, View::Design},
        {"Say where alerts should go",
         "Workflow designer, bottom left: 'Tell me when something breaks'.", anyAlertConfigured(cfg),
         View::Design},
        {"Try one run by hand", "Workflow designer: 'Test run' runs the workflow once, right now.",
         stats.runsTotal > 0, View::Design},
        {"Start watching", "Use the main button at the bottom of the sidebar. Dry run keeps every action local.",
         stats.watching, View::Watch},
    };
}

} // namespace

void App::drawSetupChecklist() {
    if (config_.settings.hideSetupChecklist) return;
    std::vector<SetupStep> steps = setupSteps(config_, engine_.stats());
    int pending = -1;
    for (size_t i = 0; i < steps.size(); ++i)
        if (!steps[i].done) {
            pending = (int)i;
            break;
        }
    if (pending < 0) return;   // all done: the strip disappears by itself

    ImVec4 accent = colorAccent();
    ImGui::PushStyleColor(ImGuiCol_ChildBg,
                          ImVec4(accent.x * 0.16f, accent.y * 0.18f, accent.z * 0.26f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(accent.x, accent.y, accent.z, 0.45f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 8));
    ImGui::SetCursorPosX(8.0f);
    ImGui::BeginChild("##setup", ImVec2(ImGui::GetContentRegionAvail().x - 8.0f, 70.0f), true,
                      ImGuiWindowFlags_NoScrollbar);

    ImGui::TextDisabled("FIRST STEPS");
    for (size_t i = 0; i < steps.size(); ++i) {
        ImGui::SameLine(0, 14);
        bool isNext = (int)i == pending;
        statusDot(steps[i].done ? colorSuccess() : (isNext ? accent : colorMuted()));
        ImGui::SameLine(0, 4);
        if (steps[i].done || !isNext) ImGui::PushStyleColor(ImGuiCol_Text, colorMuted());
        ImGui::TextUnformatted(steps[i].label.c_str());
        if (steps[i].done || !isNext) ImGui::PopStyleColor();
    }

    float buttonsWidth = ImGui::CalcTextSize("Take me there").x + ImGui::CalcTextSize("Hide these").x +
                         ImGui::GetStyle().FramePadding.x * 4 + ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::TextUnformatted(truncate(steps[(size_t)pending].hint, 140).c_str());
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - buttonsWidth));
    if (ImGui::SmallButton("Take me there")) view = steps[(size_t)pending].jumpTo;
    ImGui::SameLine();
    if (ImGui::SmallButton("Hide these")) {
        config_.settings.hideSetupChecklist = true;
        markDirty();
        setStatus("the first steps are hidden - they are only a checklist, nothing was turned off");
    }

    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void App::drawProblemBanner() {
    // The watch view already says it in letters twice this size; two red banners
    // above each other only make the window shorter.
    if (view == View::Watch) return;
    std::vector<Problem> problems = engine_.problems();
    if (problems.empty()) return;

    const Problem& latest = problems.front();
    ImVec4 danger = colorDanger();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(danger.x * 0.30f, danger.y * 0.14f, danger.z * 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, danger);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 10));

    // Sized to what it has to say: a fixed height gave the banner its own
    // scrollbar as soon as an error message was a bit longer.
    float width = ImGui::GetContentRegionAvail().x - 8.0f;
    float wrap = width - 32.0f;
    std::string detailText = truncate(replaceAll(latest.detail, "\n", "  "), 220);
    float height = ImGui::GetTextLineHeightWithSpacing() + 20.0f;
    height += ImGui::CalcTextSize(latest.message.c_str(), nullptr, false, wrap).y;
    if (!latest.detail.empty())
        height += ImGui::CalcTextSize(detailText.c_str(), nullptr, false, wrap).y +
                  ImGui::GetStyle().ItemSpacing.y;
    if (!latest.alertNote.empty()) height += ImGui::GetTextLineHeightWithSpacing();
    ImGui::SetCursorPosX(8.0f);
    ImGui::BeginChild("##problems", ImVec2(width, height), true, ImGuiWindowFlags_NoScrollbar);
    ImGui::PushStyleColor(ImGuiCol_Text, danger);
    ImGui::TextUnformatted("SOMETHING IS BROKEN");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("%s   |   %s recorded", latest.time.c_str(),
                        countOf((int)problems.size(), "problem").c_str());

    float buttonsWidth = ImGui::CalcTextSize("Show details").x + ImGui::CalcTextSize("Dismiss").x +
                         ImGui::CalcTextSize("Dismiss all").x + ImGui::GetStyle().FramePadding.x * 6 +
                         ImGui::GetStyle().ItemSpacing.x * 3;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - buttonsWidth));
    if (ImGui::SmallButton("Show details")) {
        if (!latest.projectId.empty()) {
            observedProjectIds.clear();
            observedProjectIds.insert(latest.projectId);
            selectProject(latest.projectId);
        }
        view = View::Watch;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Dismiss")) engine_.dismissProblem(latest.id);
    ImGui::SameLine();
    if (ImGui::SmallButton("Dismiss all")) engine_.clearProblems();

    ImGui::TextWrapped("%s", latest.message.c_str());
    if (!latest.detail.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorMuted());
        ImGui::TextWrapped("%s", detailText.c_str());
        ImGui::PopStyleColor();
    }
    if (!latest.alertNote.empty()) ImGui::TextDisabled("alert: %s", latest.alertNote.c_str());
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void App::drawStatusBar() {
    ImGui::Separator();
    ImGui::SetCursorPosX(12.0f);
    if (!status.empty() && monoNow() < statusUntil) {
        ImGui::PushStyleColor(ImGuiCol_Text, statusIsError ? colorDanger() : colorSuccess());
        ImGui::TextUnformatted(status.c_str());
        ImGui::PopStyleColor();
    } else {
        ImGui::TextDisabled("Configuration stored locally");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", configFile().c_str());
    }

    ImGui::SameLine(ImGui::GetContentRegionMax().x - 320.0f);
    if (dirty) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
        ImGui::TextUnformatted("unsaved changes");
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::SmallButton("Save now")) saveNow();
    } else {
        ImGui::TextDisabled("all changes saved");
    }
    ImGui::SameLine(ImGui::GetContentRegionMax().x - 90.0f);
    EngineStats stats = engine_.stats();
    ImGui::TextDisabled("%d active", stats.activeRuns);
}

void App::drawStartWatchModal() {
    if (startWatchConfirmPending) {
        ImGui::OpenPopup("Start watching?");
        startWatchConfirmPending = false;
    }
    ImGui::SetNextWindowSize(ImVec2(560, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Start watching?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;

    DangerousSummary summary = summariseSideEffects(config_, pendingWatchProjectIds);
    std::string scope = pendingWatchProjectIds.empty()
                            ? "all projects"
                            : countOf((int)pendingWatchProjectIds.size(), "project");
    ImGui::TextWrapped(
        "SLA Buddy will run %s and let its enabled workflows act. These nodes reach the outside world:",
        scope.c_str());
    ImGui::Spacing();
    ImGui::BeginChild("##dangerlist", ImVec2(0, std::min(200.0f, 24.0f + 20.0f * summary.lines.size())),
                      true);
    for (const auto& line : summary.lines) {
        ImGui::PushStyleColor(ImGuiCol_Text, colorWarning());
        ImGui::Bullet();
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextUnformatted(line.c_str());
    }
    if (summary.lines.empty()) ImGui::TextDisabled("None - the workflows only read and decide.");
    ImGui::EndChild();

    ImGui::Spacing();
    if (ImGui::Checkbox("Dry run: log the actions instead of performing them",
                        &config_.settings.dryRun))
        markDirty();
    bool ask = config_.settings.confirmDangerousNodes;
    if (ImGui::Checkbox("Ask me every time I start watching", &ask)) {
        config_.settings.confirmDangerousNodes = ask;
        markDirty();
    }

    ImGui::Spacing();
    if (ImGui::Button("Start watching", ImVec2(160, 0))) {
        engine_.setConfig(config_);
        if (pendingWatchProjectIds.empty()) engine_.start();
        else engine_.startProjects(pendingWatchProjectIds);
        pendingWatchProjectIds.clear();
        view = View::Watch;
        setStatus(config_.settings.dryRun ? "watching started in dry run mode" : "watching started");
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0))) {
        pendingWatchProjectIds.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void requestStartWatching(App& app) {
    requestStartWatchingProjects(app, {});
}

void requestStartWatchingProject(App& app, const std::string& projectId) {
    requestStartWatchingProjects(app, {projectId});
}

void requestStartWatchingProjects(App& app, const std::vector<std::string>& projectIds) {
    Config& cfg = app.config();
    DangerousSummary summary = summariseSideEffects(cfg, projectIds);
    if (summary.triggerCount == 0) {
        app.setStatus("no enabled workflow in that project has a trigger", true);
        return;
    }
    if (cfg.settings.confirmDangerousNodes && !summary.lines.empty() && !cfg.settings.dryRun) {
        app.pendingWatchProjectIds = projectIds;
        app.startWatchConfirmPending = true;
        return;
    }
    app.engine().setConfig(cfg);
    if (projectIds.empty()) app.engine().start();
    else app.engine().startProjects(projectIds);
    app.view = View::Watch;
    app.setStatus(cfg.settings.dryRun ? "project watching started in dry run mode"
                                      : "project watching started");
}

} // namespace sb
