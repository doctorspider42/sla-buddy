#pragma once
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "model/model.h"
#include "services/update_service.h"

namespace sb {

enum class View { Design, Watch, Connections, Log, Settings };

// Everything the interface needs to remember between frames. Views are plain
// functions over this struct, which keeps the ImGui code flat and readable.
class App {
public:
    App();
    ~App();

    void init();
    void draw();
    void shutdown();

    bool wantsQuit() const { return quit_; }
    // The watch view animates counters, so it asks for a faster refresh.
    bool wantsFastRefresh() const;

    Config& config() { return config_; }
    Engine& engine() { return engine_; }

    // Any edit to the config goes through here so the engine stays in sync.
    void markDirty();
    void saveNow();
    void reloadFromDisk();

    // Delete has no confirmation and a graph is easy to wreck by accident, so
    // every edit is undoable for as long as the app is open.
    void undo();
    bool canUndo() const { return !undoStack_.empty(); }
    void restoreBackup(const std::string& path);

    // True once after a new problem appeared; main.cpp turns it into a taskbar
    // blink, because a minimised window shows nothing however red it is.
    bool takeAttentionRequest();

    void setStatus(const std::string& text, bool isError = false);

    Project* selectedProject();
    Flow* selectedFlow();
    FlowNode* selectedNode();

    void selectProject(const std::string& projectId);
    void selectFlow(const std::string& flowId);

    // ---- shared UI state -------------------------------------------------
    View view = View::Design;
    std::string selectedProjectId;
    // Empty means "all projects". A non-empty set is the multi-project scope
    // shown in SLA watch.
    std::set<std::string> observedProjectIds;
    std::string selectedFlowId;
    int selectedNodeId = 0;
    std::string selectedConnectionId;
    std::string selectedRunId;
    std::string runFilterText;
    bool onlyFailedRuns = false;
    bool followLatestRun = true;
    bool logAutoScroll = true;
    bool showTimelineDetails = true;
    std::string paletteFilter;
    bool canvasNeedsLayout = true;      // re-apply stored node positions
    bool startWatchConfirmPending = false;
    std::vector<std::string> pendingWatchProjectIds;
    std::string status;
    bool statusIsError = false;
    double statusUntil = 0.0;
    bool dirty = false;
    double lastSaveTime = 0.0;

private:
    void drawSidebar();
    void drawPageHeader();
    void drawAppMenu();
    void drawSettingsView();
    void drawSetupChecklist();
    void drawProblemBanner();
    void drawStatusBar();
    void drawStartWatchModal();
    void syncEngine();
    void pushUndo();

    Config config_;
    Engine engine_;
    UpdateService updater_;
    bool quit_ = false;

    // Snapshots of the whole configuration - it is a few kilobytes, so the
    // simplest possible undo is also the safest one.
    std::vector<Config> undoStack_;
    Config undoBaseline_;
    double lastUndoPush_ = 0.0;
    size_t lastProblemCount_ = 0;
    bool attentionWanted_ = false;
};

// Views, implemented in their own translation units.
void drawDesignView(App& app);
void drawProjectsPanel(App& app);      // project / flow tree plus project settings
void drawConnectionsView(App& app);
void drawMonitorView(App& app);
void drawLogView(App& app);

// Shared widget: edits one ParamSpec-driven value. Returns true when changed.
// A node names its connection in its own parameters; a connection's own fields
// have nowhere to look, so the editor is told which connection it belongs to.
struct ParamSpec;
bool drawParamEditor(App& app, const ParamSpec& spec, std::map<std::string, std::string>& params,
                     const std::string& idPrefix, const std::string& ownerConnectionId = {});

// Button that lists the channels of a Slack workspace and writes the chosen one
// into `value`. True when something was picked.
bool slackChannelPicker(App& app, const std::string& connectionId, std::string& value,
                        const std::string& id);

// Requests that the watch loop be started, asking for confirmation first when
// the flows contain nodes that act on the outside world.
void requestStartWatching(App& app);
void requestStartWatchingProject(App& app, const std::string& projectId);
void requestStartWatchingProjects(App& app, const std::vector<std::string>& projectIds);

} // namespace sb
