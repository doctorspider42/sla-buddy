#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "core/loopback.h"
#include "model/model.h"

namespace sb {

enum class RunStatus { Running, Success, Failed, Resolved, Filtered };
enum class StepStatus { Running, Ok, Failed, Skipped, Info, DryRun };

const char* toString(RunStatus status);
const char* toString(StepStatus status);

struct RunStep {
    int nodeId = 0;
    std::string nodeType;
    std::string nodeTitle;
    StepStatus status = StepStatus::Running;
    std::string time;
    std::string summary;        // one line, always filled
    std::string detail;         // prompt / answer / command, may be long
    std::string outputTaken;    // label of the output pin that was followed
    double seconds = 0.0;
};

struct FlowRun {
    std::string id;
    std::string projectId, projectName;
    std::string flowId, flowName;
    std::string triggerLabel;
    RunStatus status = RunStatus::Running;
    std::string startedAt;
    double seconds = 0.0;
    std::vector<RunStep> steps;
    std::map<std::string, std::string> vars;
    std::string error;
    std::string resolution;
    bool dryRun = false;
    // Read back from runs.jsonl at startup: the run happened before this
    // session, so the list can say so instead of pretending it is live.
    bool fromEarlierSession = false;
};

// What the watch view shows for every trigger in every enabled flow.
struct TriggerState {
    std::string key;
    std::string projectId, projectName;
    std::string flowId, flowName;
    int nodeId = 0;
    std::string nodeTitle, nodeType;
    std::string description;      // "IMAP INBOX @ mail.client.com"
    int intervalSeconds = 60;
    double secondsUntilNext = 0.0;
    double secondsSinceLastCheck = 0.0;
    bool busy = false;
    std::string lastCheck;
    std::string lastResult;
    bool lastOk = true;
    int checks = 0;
    int fires = 0;
};

// True while a trigger has gone silent: nothing has finished checking it for
// far longer than its own interval, so "all good" would be a lie. A trigger
// that is checking right now is working, not quiet, however long it takes.
bool triggerIsQuiet(const TriggerState& state);

struct Problem {
    std::string id;
    std::string time;
    std::string source;      // "trigger", "run", "alert"
    std::string message;
    std::string detail;
    std::string projectId;
    std::string projectName;
    std::string runId;
    std::string triggerKey;  // set for "trigger" problems, empty otherwise
    bool alertSent = false;
    std::string alertNote;
};

struct EngineStats {
    bool watching = false;
    std::string startedAt;
    double uptimeSeconds = 0.0;
    int activeRuns = 0;
    int runsTotal = 0;
    int runsOk = 0;
    int runsFailed = 0;
    int checksTotal = 0;
    double lastActivitySeconds = 0.0;   // seconds since anything happened
    int enabledTriggers = 0;
    int stuckTriggers = 0;              // armed but not being checked any more
    int projectsWatching = 0;
};

class Executor;

// Owns the watching threads. The UI talks to it only through the snapshot
// getters, so the whole runtime can live on background threads without the
// interface ever blocking on a network call.
class Engine {
public:
    Engine();
    ~Engine();

    // Replaces the configuration the engine works with. Safe while watching:
    // triggers are re-read on the next scheduler tick.
    void setConfig(const Config& config);

    void start();
    void startProject(const std::string& projectId);
    void startProjects(const std::vector<std::string>& projectIds);
    void stopProject(const std::string& projectId);
    void stop();
    bool watching() const { return watching_; }
    bool watchingProject(const std::string& projectId) const;
    std::vector<std::string> watchedProjects() const;

    // Fires one flow by hand. Used by the designer's test button and by the
    // manual trigger node.
    void runManually(const std::string& projectId, const std::string& flowId, int triggerNodeId);

    // Sends a test message through a project's alert channel.
    void sendTestAlert(const std::string& projectId);

    std::vector<FlowRun> runs() const;
    bool run(const std::string& runId, FlowRun& out) const;
    std::vector<TriggerState> triggers() const;
    std::vector<Problem> problems() const;
    EngineStats stats() const;

    void clearProblems();
    void dismissProblem(const std::string& problemId);
    void clearRuns();

    // ---- used by Executor -------------------------------------------------
    std::string beginRun(FlowRun proto);
    int beginStep(const std::string& runId, RunStep step);
    void finishStep(const std::string& runId, int stepIndex, StepStatus status,
                    const std::string& summary, const std::string& detail = {},
                    const std::string& outputTaken = {}, double seconds = 0.0);
    void setRunVars(const std::string& runId, const std::map<std::string, std::string>& vars);
    void finishRun(const std::string& runId, RunStatus status, const std::string& error = {},
                   const std::string& resolution = {});
    void reportProblem(const std::string& source, const std::string& message,
                       const std::string& detail, const std::string& projectId,
                       const std::string& runId, const std::string& triggerKey = {});
    bool stopping() const { return stopRequested_; }
    bool dryRun() const;

    // "Have I handled this before?" - the memory behind the dedupe node, the
    // handled mail uids, the rows a SQL trigger has already worked through and the
    // items an HTTP trigger has seen. True means the key is new and was just
    // remembered; false leaves the time it was first seen in `firstSeenOut`.
    // `windowSeconds` of 0 remembers for as long as the app runs. Nothing is
    // written to disk: a restart deliberately starts with a clean memory rather
    // than with a stale one.
    bool rememberKey(const std::string& scope, const std::string& key, double windowSeconds,
                     int maxKeys, std::string& firstSeenOut);
    std::set<std::string> rememberedKeys(const std::string& scope) const;

private:
    struct Job {
        std::function<void()> work;
    };

    // Keys a trigger or a dedupe node has already handled, oldest first so the
    // cap throws away the oldest rather than whichever sorts lowest.
    struct SeenKeys {
        std::map<std::string, std::pair<double, std::string>> entries;   // key -> (mono, local time)
        std::deque<std::string> order;
    };

    // A webhook trigger's open port. It stays open while its project is watched,
    // so calls that arrive between two checks wait in the socket's backlog
    // instead of being refused.
    struct WebhookListener {
        std::shared_ptr<LoopbackServer> server;
        int port = 0;
    };

    void schedulerLoop();
    void workerLoop();
    void enqueue(std::function<void()> work);
    void pollTrigger(const std::string& triggerKey);
    // Seconds until this trigger should be checked again. A clock-based schedule
    // answers with the time until its next slot; everything else with its
    // interval.
    double nextDelayFor(const FlowNode& node, const TriggerState& state) const;
    std::shared_ptr<LoopbackServer> webhookListener(const std::string& triggerKey, int port,
                                                    std::string& error);
    void closeWebhooks(const std::function<bool(const std::string&)>& keep);
    // What one poll of each of the newer trigger kinds does. Split out because
    // pollTrigger was already the longest function in the engine.
    void pollWebhook(const Project& project, const Flow& flow, const FlowNode& node,
                     const std::string& key, std::string& result, bool& ok, int& fired);
    void pollHttp(const Project& project, const Flow& flow, const FlowNode& node,
                  const std::string& key, std::string& result, bool& ok, int& fired);
    void pollFolder(const Project& project, const Flow& flow, const FlowNode& node,
                    const std::string& key, std::string& result, bool& ok, int& fired);
    void executeFlow(const Project& project, const Flow& flow, int startNodeId,
                     const std::string& triggerLabel, std::map<std::string, std::string> vars);
    void rebuildTriggers();
    void deliverAlert(const Problem& problem, const std::string& projectId);
    Config configSnapshot() const;
    void loadRunHistory();
    void persistRun(const FlowRun& run);
    void trimRunHistoryFile();          // call with runsFileMutex_ held

    mutable std::mutex configMutex_;
    Config config_;

    mutable std::mutex stateMutex_;
    std::deque<FlowRun> runs_;
    std::vector<Problem> problems_;
    std::map<std::string, TriggerState> triggers_;
    std::map<std::string, double> nextDue_;              // trigger key -> steady clock deadline
    std::map<std::string, double> lastCheckMono_;        // trigger key -> last finished check
    std::map<std::string, SeenKeys> seen_;                // scope -> keys already handled
    std::map<std::string, std::string> lastSlackTs_;      // trigger key -> newest message seen
    std::map<std::string, std::string> lastHttpBody_;     // trigger key -> answer seen last time
    std::map<std::string, std::string> lastAlertText_;    // dedupe key -> message
    std::map<std::string, double> lastAlertAt_;
    std::set<std::string> watchedProjectIds_;
    EngineStats stats_;

    std::atomic<bool> watching_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<int> activeRuns_{0};
    // Mirrored out of the settings so run recording never has to touch config_.
    std::atomic<int> maxRunHistory_{200};
    double startedMono_ = 0.0;
    double lastActivityMono_ = 0.0;

    // The run history file is written from workers, never under stateMutex_:
    // the UI must not wait on a disk write to draw a frame.
    mutable std::mutex runsFileMutex_;
    int runsFileLines_ = 0;

    // Open webhook ports. Its own mutex: accepting a call must not hold up the
    // interface, which reads state under stateMutex_ on every frame.
    mutable std::mutex webhookMutex_;
    std::map<std::string, WebhookListener> webhooks_;

    std::thread scheduler_;
    std::vector<std::thread> workers_;
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<Job> queue_;
    std::atomic<bool> shuttingDown_{false};

    friend class Executor;
};

// Seconds since an arbitrary fixed point; shared by engine and UI for timers.
double monoNow();

} // namespace sb
