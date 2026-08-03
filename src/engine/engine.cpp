#include "engine/engine.h"

#include <algorithm>
#include <chrono>
#include <fstream>

#include <json.hpp>

#include "core/http.h"
#include "core/jsonvars.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/schedule.h"
#include "core/strutil.h"
#include "engine/executor.h"
#include "model/nodespec.h"
#include "services/email_service.h"
#include "services/slack_service.h"
#include "services/sql_service.h"

using nlohmann::json;

namespace sb {

namespace {
constexpr const char* kSrc = "engine";
// Six rather than four: a webhook trigger is checked every couple of seconds and
// a "Wait" node occupies its worker for as long as it waits, so a busy workspace
// should not be able to run out of hands.
constexpr int kWorkerCount = 6;
constexpr double kAlertDedupeSeconds = 300.0;
// A trigger is quiet once nothing has checked it for this long.
constexpr double kQuietFloorSeconds = 90.0;
constexpr double kQuietIntervalFactor = 3.0;
// Lines kept in runs.jsonl, and the size at which it is rewritten. Trimming
// with slack keeps the rewrite out of the way of most finished runs.
constexpr int kRunFileMaxLines = 2000;
constexpr int kRunFileTrimAt = 2400;

std::string triggerKey(const std::string& projectId, const std::string& flowId, int nodeId) {
    return projectId + "/" + flowId + "/" + std::to_string(nodeId);
}

bool isPollingTrigger(const std::string& type) {
    return type == "trigger.email" || type == "trigger.schedule" || type == "trigger.sql" ||
           type == "trigger.slack" || type == "trigger.webhook" || type == "trigger.http" ||
           type == "trigger.file";
}

// A schedule node that fires at a time of day rather than on an interval.
bool isClockSchedule(const FlowNode& node) {
    return node.type == "trigger.schedule" &&
           node.param("mode", "every N seconds") == "at a time of day";
}

std::map<std::string, std::string> slackVars(const SlackFetchResult& fetch,
                                             const SlackMessage& message) {
    return {
        {"slack.text", message.text},
        {"slack.user", message.user},
        {"slack.user_name", message.userName},
        {"slack.channel", fetch.channelName},
        {"slack.channel_id", fetch.channelId},
        {"slack.ts", message.ts},
        {"slack.thread_ts", message.threadTs},
        {"slack.permalink", message.permalink},
    };
}

std::map<std::string, std::string> parseKeyValueLines(const std::string& text) {
    std::map<std::string, std::string> out;
    for (const auto& line : splitLines(text)) {
        std::string l = trim(line);
        if (l.empty() || l[0] == '#') continue;
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        out[trim(l.substr(0, eq))] = trim(l.substr(eq + 1));
    }
    return out;
}

std::string runsFile() {
#if defined(_WIN32)
    return configDir() + "\\runs.jsonl";
#else
    return configDir() + "/runs.jsonl";
#endif
}

// paths.h has no append helper and rewriting the whole history for every
// finished run would be wasteful, so this is the one place that opens a file.
bool appendLine(const std::string& path, const std::string& line) {
    std::ofstream f(path, std::ios::binary | std::ios::app);
    if (!f) return false;
    f.write(line.data(), (std::streamsize)line.size());
    f.put('\n');
    return f.good();
}

RunStatus runStatusFromString(const std::string& text) {
    for (RunStatus status : {RunStatus::Running, RunStatus::Success, RunStatus::Failed,
                             RunStatus::Resolved, RunStatus::Filtered})
        if (text == toString(status)) return status;
    return RunStatus::Failed;
}

StepStatus stepStatusFromString(const std::string& text) {
    for (StepStatus status : {StepStatus::Running, StepStatus::Ok, StepStatus::Failed,
                              StepStatus::Skipped, StepStatus::Info, StepStatus::DryRun})
        if (text == toString(status)) return status;
    return StepStatus::Info;
}

// One run as one line. The step details and the variables are left out on
// purpose: they carry mailbox bodies and AI prompts, which have no business
// sitting in a plain file long after the run is over.
std::string runToJsonLine(const FlowRun& run) {
    json j;
    j["id"] = run.id;
    j["project_id"] = run.projectId;
    j["project"] = run.projectName;
    j["flow_id"] = run.flowId;
    j["flow"] = run.flowName;
    j["trigger"] = run.triggerLabel;
    j["status"] = toString(run.status);
    j["started_at"] = run.startedAt;
    j["seconds"] = run.seconds;
    j["error"] = run.error;
    j["resolution"] = run.resolution;
    j["dry_run"] = run.dryRun;
    json steps = json::array();
    for (const auto& step : run.steps) {
        json js;
        js["node_id"] = step.nodeId;
        js["node_type"] = step.nodeType;
        js["title"] = step.nodeTitle;
        js["status"] = toString(step.status);
        js["time"] = step.time;
        js["summary"] = step.summary;
        js["output"] = step.outputTaken;
        js["seconds"] = step.seconds;
        steps.push_back(std::move(js));
    }
    j["steps"] = std::move(steps);
    // Mail and AI answers are not always valid UTF-8; replace instead of throwing.
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

bool runFromJson(const json& j, FlowRun& out) {
    if (!j.is_object()) return false;
    out.id = j.value("id", std::string());
    if (out.id.empty()) return false;
    out.projectId = j.value("project_id", std::string());
    out.projectName = j.value("project", std::string());
    out.flowId = j.value("flow_id", std::string());
    out.flowName = j.value("flow", std::string());
    out.triggerLabel = j.value("trigger", std::string());
    out.status = runStatusFromString(j.value("status", std::string()));
    out.startedAt = j.value("started_at", std::string());
    out.seconds = j.value("seconds", 0.0);
    out.error = j.value("error", std::string());
    out.resolution = j.value("resolution", std::string());
    out.dryRun = j.value("dry_run", false);
    if (j.contains("steps") && j["steps"].is_array()) {
        for (const auto& js : j["steps"]) {
            if (!js.is_object()) continue;
            RunStep step;
            step.nodeId = js.value("node_id", 0);
            step.nodeType = js.value("node_type", std::string());
            step.nodeTitle = js.value("title", std::string());
            step.status = stepStatusFromString(js.value("status", std::string()));
            step.time = js.value("time", std::string());
            step.summary = js.value("summary", std::string());
            step.outputTaken = js.value("output", std::string());
            step.seconds = js.value("seconds", 0.0);
            out.steps.push_back(std::move(step));
        }
    }
    out.fromEarlierSession = true;
    return true;
}
} // namespace

double monoNow() {
    static const auto origin = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - origin).count();
}

bool triggerIsQuiet(const TriggerState& state) {
    if (state.busy) return false;
    double limit = std::max(kQuietFloorSeconds, kQuietIntervalFactor * state.intervalSeconds);
    return state.secondsSinceLastCheck > limit;
}

const char* toString(RunStatus status) {
    switch (status) {
        case RunStatus::Running:  return "running";
        case RunStatus::Success:  return "done";
        case RunStatus::Failed:   return "failed";
        case RunStatus::Resolved: return "resolved";
        case RunStatus::Filtered: return "filtered out";
    }
    return "?";
}

const char* toString(StepStatus status) {
    switch (status) {
        case StepStatus::Running: return "running";
        case StepStatus::Ok:      return "ok";
        case StepStatus::Failed:  return "failed";
        case StepStatus::Skipped: return "skipped";
        case StepStatus::Info:    return "info";
        case StepStatus::DryRun:  return "dry run";
    }
    return "?";
}

// ---------------------------------------------------------------- lifecycle
Engine::Engine() {
    lastActivityMono_ = monoNow();
    // Before the workers exist, so nothing can be writing the file yet.
    loadRunHistory();
    for (int i = 0; i < kWorkerCount; ++i) workers_.emplace_back([this] { workerLoop(); });
}

Engine::~Engine() {
    stop();
    shuttingDown_ = true;
    stopRequested_ = true;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.clear();
    }
    queueCv_.notify_all();
    for (auto& t : workers_)
        if (t.joinable()) t.join();
}

void Engine::setConfig(const Config& config) {
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        config_ = config;
    }
    maxRunHistory_ = std::max(20, config.settings.maxRunHistory);
    std::set<std::string> validProjectIds;
    for (const auto& project : config.projects) validProjectIds.insert(project.id);
    for (const auto& projectId : watchedProjects())
        if (!validProjectIds.count(projectId)) stopProject(projectId);
    rebuildTriggers();
}

Config Engine::configSnapshot() const {
    std::lock_guard<std::mutex> lock(configMutex_);
    return config_;
}

bool Engine::dryRun() const {
    std::lock_guard<std::mutex> lock(configMutex_);
    return config_.settings.dryRun;
}

void Engine::start() {
    Config cfg = configSnapshot();
    std::vector<std::string> projectIds;
    projectIds.reserve(cfg.projects.size());
    for (const auto& project : cfg.projects) projectIds.push_back(project.id);
    startProjects(projectIds);
}

void Engine::startProject(const std::string& projectId) {
    startProjects({projectId});
}

void Engine::startProjects(const std::vector<std::string>& projectIds) {
    Config cfg = configSnapshot();
    std::set<std::string> validIds;
    for (const auto& project : cfg.projects) validIds.insert(project.id);

    rebuildTriggers();
    bool startScheduler = !watching_;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        std::set<std::string> added;
        for (const auto& projectId : projectIds)
            if (validIds.count(projectId) && watchedProjectIds_.insert(projectId).second)
                added.insert(projectId);
        if (watchedProjectIds_.empty()) return;

        if (startScheduler) {
            stopRequested_ = false;
            watching_ = true;
            startedMono_ = monoNow();
            stats_.startedAt = nowIso();
        }
        stats_.projectsWatching = (int)watchedProjectIds_.size();

        // Stagger the first checks slightly so a dozen mailboxes do not all
        // fire in the same second. Schedules wait a full interval unless the
        // node asks to run right away.
        double now = monoNow();
        int index = 0;
        for (auto& [key, state] : triggers_) {
            if (!added.count(state.projectId)) continue;
            bool immediate = true;
            double delay = state.intervalSeconds;
            if (state.nodeType == "trigger.schedule") {
                Project* project = cfg.findProject(state.projectId);
                Flow* flow = project ? project->findFlow(state.flowId) : nullptr;
                const FlowNode* node = flow ? flow->findNode(state.nodeId) : nullptr;
                immediate = node && node->paramBool("run_on_start", false);
                if (node) delay = nextDelayFor(*node, state);
            }
            nextDue_[key] = immediate ? now + 1.0 + 0.4 * index : now + delay;
            state.secondsUntilNext = nextDue_[key] - now;
            // The silence clock only means anything while watching, so every
            // trigger gets a fresh one instead of counting the paused hours.
            lastCheckMono_[key] = now;
            state.secondsSinceLastCheck = 0.0;
            ++index;
        }
        int enabled = 0;
        for (const auto& [key, state] : triggers_)
            if (watchedProjectIds_.count(state.projectId)) ++enabled;
        stats_.enabledTriggers = enabled;
    }
    if (startScheduler) {
        scheduler_ = std::thread([this] { schedulerLoop(); });
        SB_LOG_INFO(kSrc, "watching started");
    } else {
        SB_LOG_INFO(kSrc, "project added to watching");
    }
}

void Engine::stopProject(const std::string& projectId) {
    bool stopEverything = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        watchedProjectIds_.erase(projectId);
        for (auto& [key, state] : triggers_)
            if (state.projectId == projectId) {
                state.busy = false;
                state.secondsUntilNext = 0.0;
            }
        stats_.projectsWatching = (int)watchedProjectIds_.size();
        int enabled = 0;
        for (const auto& [key, state] : triggers_)
            if (watchedProjectIds_.count(state.projectId)) ++enabled;
        stats_.enabledTriggers = enabled;
        stopEverything = watchedProjectIds_.empty();
    }
    if (stopEverything) stop();
    else SB_LOG_INFO(kSrc, "project removed from watching");
}

void Engine::stop() {
    if (!watching_) return;
    stopRequested_ = true;
    watching_ = false;
    if (scheduler_.joinable()) scheduler_.join();
    // Drop work that has not started yet; jobs already in a worker finish on
    // their own (a running AI agent is not killed halfway through).
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        watchedProjectIds_.clear();
        stats_.projectsWatching = 0;
        stats_.enabledTriggers = 0;
        stats_.stuckTriggers = 0;
        for (auto& [key, state] : triggers_) {
            state.busy = false;
            state.secondsUntilNext = 0.0;
        }
    }
    // Nothing is listening any more, so the ports go back: leaving them open
    // would be a service the user did not ask for.
    closeWebhooks(nullptr);
    SB_LOG_INFO(kSrc, "watching stopped");
}

bool Engine::watchingProject(const std::string& projectId) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return watchedProjectIds_.count(projectId) != 0;
}

std::vector<std::string> Engine::watchedProjects() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return {watchedProjectIds_.begin(), watchedProjectIds_.end()};
}

void Engine::enqueue(std::function<void()> work) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.push_back(Job{std::move(work)});
    }
    queueCv_.notify_one();
}

void Engine::workerLoop() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this] { return shuttingDown_ || !queue_.empty(); });
            if (shuttingDown_ && queue_.empty()) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        try {
            job.work();
        } catch (const std::exception& e) {
            SB_LOG_ERROR(kSrc, std::string("unhandled exception in a worker: ") + e.what());
        } catch (...) {
            SB_LOG_ERROR(kSrc, "unhandled unknown exception in a worker");
        }
    }
}

void Engine::schedulerLoop() {
    while (watching_ && !stopRequested_) {
        std::vector<std::string> due;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            double now = monoNow();
            int quiet = 0;
            for (auto& [key, state] : triggers_) {
                if (!watchedProjectIds_.count(state.projectId)) {
                    state.secondsUntilNext = 0.0;
                    state.secondsSinceLastCheck = 0.0;
                    continue;
                }
                state.secondsUntilNext = std::max(0.0, nextDue_[key] - now);
                state.secondsSinceLastCheck = now - lastCheckMono_[key];
                if (triggerIsQuiet(state)) ++quiet;
                if (state.busy) continue;
                if (nextDue_[key] <= now) {
                    state.busy = true;
                    due.push_back(key);
                }
            }
            stats_.stuckTriggers = quiet;
        }
        for (const auto& key : due) enqueue([this, key] { pollTrigger(key); });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

// ------------------------------------------------------------------ triggers
double Engine::nextDelayFor(const FlowNode& node, const TriggerState& state) const {
    if (!isClockSchedule(node)) return std::max(1, state.intervalSeconds);
    DayMask days = parseDays(node.param("days", "Mon-Fri"));
    int at = 0;
    if (!parseTimeOfDay(node.param("at_time", "08:30"), at) || !days.any()) {
        // A node nobody can read the time off should not spin: it is checked once
        // an hour, says so on the canvas, and fires nothing.
        return 3600.0;
    }
    double seconds = secondsUntilNextOccurrence(at, days, std::time(nullptr));
    return seconds > 0.0 ? seconds : 3600.0;
}

std::shared_ptr<LoopbackServer> Engine::webhookListener(const std::string& triggerKey, int port,
                                                        std::string& error) {
    std::lock_guard<std::mutex> lock(webhookMutex_);
    auto it = webhooks_.find(triggerKey);
    if (it != webhooks_.end() && it->second.port == port && it->second.server &&
        it->second.server->listening())
        return it->second.server;

    // The port changed, or this is the first check: the old socket has to go
    // before the new one can have it.
    if (it != webhooks_.end() && it->second.server) it->second.server->close();

    WebhookListener listener;
    listener.port = port;
    listener.server = std::make_shared<LoopbackServer>();
    if (!listener.server->listenOn(port, error)) {
        webhooks_.erase(triggerKey);
        return nullptr;
    }
    SB_LOG_INFO(kSrc, "webhook listening on http://127.0.0.1:" + std::to_string(port));
    webhooks_[triggerKey] = listener;
    return listener.server;
}

void Engine::closeWebhooks(const std::function<bool(const std::string&)>& keep) {
    std::lock_guard<std::mutex> lock(webhookMutex_);
    for (auto it = webhooks_.begin(); it != webhooks_.end();) {
        if (keep && keep(it->first)) {
            ++it;
            continue;
        }
        if (it->second.server) {
            it->second.server->stop();
            it->second.server->close();
        }
        it = webhooks_.erase(it);
    }
}

bool Engine::rememberKey(const std::string& scope, const std::string& key, double windowSeconds,
                         int maxKeys, std::string& firstSeenOut) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    SeenKeys& set = seen_[scope];
    double now = monoNow();

    // Expiring on the way in keeps the memory from growing for a flow that runs
    // once an hour with a window of a day.
    if (windowSeconds > 0.0) {
        while (!set.order.empty()) {
            auto oldest = set.entries.find(set.order.front());
            if (oldest == set.entries.end()) {
                set.order.pop_front();
                continue;
            }
            if (now - oldest->second.first <= windowSeconds) break;
            set.entries.erase(oldest);
            set.order.pop_front();
        }
    }

    auto existing = set.entries.find(key);
    if (existing != set.entries.end()) {
        firstSeenOut = existing->second.second;
        return false;
    }

    firstSeenOut = clockHM();
    set.entries[key] = {now, firstSeenOut};
    set.order.push_back(key);
    while ((int)set.entries.size() > std::max(10, maxKeys) && !set.order.empty()) {
        std::string oldest = set.order.front();
        set.order.pop_front();
        set.entries.erase(oldest);
    }
    return true;
}

std::set<std::string> Engine::rememberedKeys(const std::string& scope) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    std::set<std::string> out;
    auto it = seen_.find(scope);
    if (it == seen_.end()) return out;
    for (const auto& [key, when] : it->second.entries) out.insert(key);
    return out;
}

void Engine::rebuildTriggers() {
    Config cfg = configSnapshot();
    std::lock_guard<std::mutex> lock(stateMutex_);

    std::map<std::string, TriggerState> fresh;
    int enabled = 0;
    for (const auto& project : cfg.projects) {
        for (const auto& flow : project.flows) {
            if (!flow.enabled) continue;
            for (const auto* node : flow.triggerNodes()) {
                if (!isPollingTrigger(node->type)) continue;
                std::string key = triggerKey(project.id, flow.id, node->id);
                TriggerState state;
                auto existing = triggers_.find(key);
                if (existing != triggers_.end()) state = existing->second;
                state.key = key;
                state.projectId = project.id;
                state.projectName = project.name;
                state.flowId = flow.id;
                state.flowName = flow.name;
                state.nodeId = node->id;
                state.nodeTitle = node->title;
                state.nodeType = node->type;

                if (node->type == "trigger.email") {
                    const Connection* conn = cfg.findConnection(node->param("connection"));
                    state.intervalSeconds = std::max(5, node->paramInt("poll_seconds",
                                                                       cfg.settings.defaultPollSeconds));
                    state.description = conn ? ("IMAP " + node->param("folder", "INBOX") + " @ " +
                                                conn->param("imap_host", "?"))
                                             : "no mailbox selected";
                } else if (node->type == "trigger.slack") {
                    const Connection* conn = cfg.findConnection(node->param("connection"));
                    state.intervalSeconds = std::max(5, node->paramInt("poll_seconds",
                                                                       cfg.settings.defaultPollSeconds));
                    std::string channel = node->param("channel");
                    if (channel.empty() && conn) channel = conn->param("default_channel", "?");
                    state.description = conn ? ("Slack " + channel + " @ " + conn->name)
                                             : "no Slack workspace selected";
                } else if (node->type == "trigger.sql") {
                    const Connection* conn = cfg.findConnection(node->param("connection"));
                    state.intervalSeconds = std::max(5, node->paramInt("poll_seconds", 120));
                    state.description = conn ? (conn->param("driver", "sql") + " " +
                                                conn->param("database", ""))
                                             : "no database selected";
                } else if (node->type == "trigger.webhook") {
                    state.intervalSeconds = std::max(1, node->paramInt("poll_seconds", 2));
                    state.description = "listening on http://127.0.0.1:" +
                                        std::to_string(node->paramInt("port", 53690)) +
                                        node->param("path", "/sla");
                } else if (node->type == "trigger.http") {
                    state.intervalSeconds = std::max(5, node->paramInt("poll_seconds", 120));
                    state.description = node->param("method", "GET") + " " +
                                        truncate(node->param("url"), 60);
                } else if (node->type == "trigger.file") {
                    state.intervalSeconds = std::max(5, node->paramInt("poll_seconds", 60));
                    std::string dir = trim(node->param("directory"));
                    state.description = dir.empty() ? "no folder selected" : ("folder " + dir);
                } else if (isClockSchedule(*node)) {
                    DayMask days = parseDays(node->param("days", "Mon-Fri"));
                    int at = 0;
                    bool valid = parseTimeOfDay(node->param("at_time", "08:30"), at) && days.any();
                    // The nominal period is the longest legitimate silence, so a
                    // schedule that only fires on Mondays is not reported as
                    // stuck on a Wednesday.
                    state.intervalSeconds = largestGapDays(days) * 24 * 3600;
                    state.description = valid ? (days.label() + " at " + formatTimeOfDay(at))
                                              : "the time or the days are not readable";
                } else {
                    state.intervalSeconds = std::max(5, node->paramInt("interval_seconds", 300));
                    state.description = "every " + humanDuration(state.intervalSeconds);
                }
                fresh[key] = state;
                if (watchedProjectIds_.count(project.id)) ++enabled;
            }
        }
    }

    // Preserve pending deadlines for triggers that survived the edit.
    std::map<std::string, double> freshDue;
    std::map<std::string, double> freshLastCheck;
    double now = monoNow();
    for (auto& [key, state] : fresh) {
        auto it = nextDue_.find(key);
        freshDue[key] = (it != nextDue_.end()) ? it->second : now + 1.0;
        if (freshDue[key] > now + state.intervalSeconds)
            freshDue[key] = now + state.intervalSeconds;
        // A trigger that has just appeared is not quiet, it is new.
        auto checked = lastCheckMono_.find(key);
        freshLastCheck[key] = (checked != lastCheckMono_.end()) ? checked->second : now;
        state.secondsSinceLastCheck = now - freshLastCheck[key];
    }
    triggers_ = std::move(fresh);
    nextDue_ = std::move(freshDue);
    lastCheckMono_ = std::move(freshLastCheck);
    stats_.enabledTriggers = enabled;
    stats_.projectsWatching = (int)watchedProjectIds_.size();

    // A webhook whose node was deleted, renumbered or disabled has to give its
    // port back, or the next edit cannot bind it again. Locks are always taken in
    // this order - state, then webhooks - and never the other way round.
    closeWebhooks([this](const std::string& key) { return triggers_.count(key) != 0; });
}

void Engine::pollTrigger(const std::string& key) {
    TriggerState state;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        auto it = triggers_.find(key);
        if (it == triggers_.end()) return;
        if (!watchedProjectIds_.count(it->second.projectId)) {
            it->second.busy = false;
            return;
        }
        state = it->second;
    }

    Config cfg = configSnapshot();
    Project* projectPtr = cfg.findProject(state.projectId);
    Flow* flowPtr = projectPtr ? projectPtr->findFlow(state.flowId) : nullptr;
    const FlowNode* node = flowPtr ? flowPtr->findNode(state.nodeId) : nullptr;

    std::string result;
    bool ok = true;
    int fired = 0;

    if (!node || !projectPtr || !flowPtr) {
        result = "the flow or trigger no longer exists";
        ok = false;
    } else if (node->type == "trigger.schedule") {
        result = "tick";
        std::map<std::string, std::string> vars{{"tick.time", nowIso()}};
        executeFlow(*projectPtr, *flowPtr, node->id, "schedule " + nowIso(), vars);
        fired = 1;
    } else if (node->type == "trigger.email") {
        const Connection* conn = cfg.findConnection(node->param("connection"));
        if (!conn) {
            result = "no mailbox connection is selected on the trigger";
            ok = false;
        } else {
            std::set<std::string> seen = rememberedKeys("uid/" + key);
            std::string folder = node->param("folder", "INBOX");
            EmailFetchResult fetch = EmailService::fetch(*conn, folder,
                                                        node->paramBool("unseen_only", true),
                                                        node->paramInt("max_per_poll", 5), seen);
            if (!fetch.ok) {
                result = fetch.error;
                ok = false;
            } else if (fetch.messages.empty()) {
                result = "no new mail" + (fetch.scanned > 0
                                              ? " (" + std::to_string(fetch.scanned) + " already handled)"
                                              : "");
            } else {
                result = "new " + countOf((int)fetch.messages.size(), "message");
                for (const auto& msg : fetch.messages) {
                    if (stopRequested_) break;
                    std::map<std::string, std::string> vars{
                        {"email.uid", msg.uid},
                        {"email.from", msg.from},
                        {"email.from_name", msg.fromName},
                        {"email.to", msg.to},
                        {"email.subject", msg.subject},
                        {"email.body", msg.body},
                        {"email.date", msg.date},
                        {"email.message_id", msg.messageId},
                    };
                    std::string firstSeen;
                    rememberKey("uid/" + key, msg.uid, 0.0, 2000, firstSeen);
                    executeFlow(*projectPtr, *flowPtr, node->id,
                                "mail from " + (msg.from.empty() ? "?" : msg.from) + ": " +
                                    truncate(msg.subject, 60),
                                vars);
                    ++fired;
                    if (node->paramBool("mark_seen", true)) {
                        std::string markError;
                        if (!EmailService::markSeen(*conn, folder, msg.uid, markError))
                            SB_LOG_WARN(kSrc, markError);
                    }
                }
            }
        }
    } else if (node->type == "trigger.slack") {
        const Connection* conn = cfg.findConnection(node->param("connection"));
        if (!conn) {
            result = "no Slack workspace is selected on the trigger";
            ok = false;
        } else {
            // Without a cursor the trigger has never looked at this channel. It
            // only remembers where "now" is instead of replaying the backlog.
            std::string since;
            bool started = false;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                auto it = lastSlackTs_.find(key);
                started = it != lastSlackTs_.end();
                if (started) since = it->second;
            }
            SlackFetchResult fetch =
                SlackService::fetch(*conn, node->param("channel"), since,
                                    started ? std::max(1, node->paramInt("max_per_poll", 5)) : 1,
                                    node->paramBool("ignore_bots", true));
            if (!fetch.ok) {
                result = fetch.error;
                ok = false;
            } else {
                if (!fetch.newestTs.empty() || !started) {
                    std::lock_guard<std::mutex> lock(stateMutex_);
                    lastSlackTs_[key] = fetch.newestTs;
                }
                if (!started) {
                    result = "watching #" + fetch.channelName +
                             " - messages written from now on start the flow";
                } else if (fetch.messages.empty()) {
                    result = "no new messages" +
                             (fetch.skipped > 0
                                  ? " (" + std::to_string(fetch.skipped) + " ignored)"
                                  : "");
                } else {
                    result = "new " + countOf((int)fetch.messages.size(), "message") + " in #" +
                             fetch.channelName;
                    for (const auto& message : fetch.messages) {
                        if (stopRequested_) break;
                        executeFlow(*projectPtr, *flowPtr, node->id,
                                    "slack #" + fetch.channelName + " from " +
                                        (message.userName.empty() ? "?" : message.userName) + ": " +
                                        truncate(message.text, 60),
                                    slackVars(fetch, message));
                        ++fired;
                    }
                }
            }
        }
    } else if (node->type == "trigger.sql") {
        const Connection* conn = cfg.findConnection(node->param("connection"));
        if (!conn) {
            result = "no database connection is selected on the trigger";
            ok = false;
        } else {
            SqlResult query = SqlService::query(*conn, node->param("query"));
            if (!query.ok) {
                result = query.error;
                ok = false;
            } else if (query.rows.empty()) {
                result = "no matching rows";
            } else {
                int maxRows = std::max(1, node->paramInt("max_rows", 10));
                std::string uniqueColumn = trim(node->param("unique_column"));
                int skipped = 0;
                for (size_t i = 0; i < query.rows.size() && fired < maxRows; ++i) {
                    if (stopRequested_) break;
                    std::map<std::string, std::string> vars;
                    for (const auto& [column, value] : query.rowMap(i))
                        vars["row." + column] = value;
                    vars["row.json"] = query.rowJson(i);
                    vars["row.count"] = std::to_string(query.rows.size());

                    // A query that does not change what it selects would otherwise
                    // start the same flow on every check.
                    if (!uniqueColumn.empty()) {
                        auto it = vars.find("row." + uniqueColumn);
                        if (it == vars.end()) {
                            result = "the query has no column called '" + uniqueColumn + "'";
                            ok = false;
                            break;
                        }
                        std::string firstSeen;
                        if (!rememberKey("row/" + key, it->second, 0.0, 5000, firstSeen)) {
                            ++skipped;
                            continue;
                        }
                    }
                    executeFlow(*projectPtr, *flowPtr, node->id,
                                "row " + std::to_string(i + 1) + " of " +
                                    std::to_string(query.rows.size()),
                                vars);
                    ++fired;
                }
                if (ok)
                    result = countOf((int)query.rows.size(), "row") + ", handling " +
                             std::to_string(fired) +
                             (skipped > 0 ? " (" + std::to_string(skipped) + " already handled)" : "");
            }
        }
    } else if (node->type == "trigger.webhook") {
        pollWebhook(*projectPtr, *flowPtr, *node, key, result, ok, fired);
    } else if (node->type == "trigger.http") {
        pollHttp(*projectPtr, *flowPtr, *node, key, result, ok, fired);
    } else if (node->type == "trigger.file") {
        pollFolder(*projectPtr, *flowPtr, *node, key, result, ok, fired);
    }

    int healed = 0;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        auto it = triggers_.find(key);
        if (it != triggers_.end()) {
            it->second.busy = false;
            it->second.lastCheck = clockHM();
            it->second.lastResult = result;
            it->second.lastOk = ok;
            it->second.checks += 1;
            it->second.fires += fired;
            double delay = node ? nextDelayFor(*node, it->second) : it->second.intervalSeconds;
            it->second.secondsUntilNext = delay;
            it->second.secondsSinceLastCheck = 0.0;
            nextDue_[key] = monoNow() + delay;
            lastCheckMono_[key] = monoNow();
        }
        stats_.checksTotal += 1;
        lastActivityMono_ = monoNow();

        // A trigger that works again withdraws its own earlier complaints: a
        // ten second outage must not leave the board red for the rest of the
        // day. Problems from failed runs are not touched - those really failed.
        if (ok) {
            size_t before = problems_.size();
            problems_.erase(std::remove_if(problems_.begin(), problems_.end(),
                                           [&](const Problem& p) {
                                               return p.source == "trigger" && p.triggerKey == key;
                                           }),
                            problems_.end());
            healed = (int)(before - problems_.size());
        }
    }

    if (healed > 0) {
        SB_LOG_INFO(kSrc, state.projectName + " / " + state.flowName + ": " + state.nodeTitle +
                              " works again - cleared " + countOf(healed, "problem"));
    }

    if (!ok) {
        reportProblem("trigger", state.projectName + " / " + state.flowName + ": " + state.nodeTitle +
                                    " could not run",
                      result, state.projectId, {}, key);
    }
}

// ------------------------------------------------------- the newer triggers
void Engine::pollWebhook(const Project& project, const Flow& flow, const FlowNode& node,
                         const std::string& key, std::string& result, bool& ok, int& fired) {
    int port = std::max(1, std::min(65535, node.paramInt("port", 53690)));
    std::string path = trim(node.param("path", "/sla"));
    if (path.empty() || path[0] != '/') path = "/" + path;
    std::string secret = trim(resolveSecret(node.param("secret")));
    std::string reply = node.param("reply", "{\"ok\":true}");

    std::string error;
    std::shared_ptr<LoopbackServer> server = webhookListener(key, port, error);
    if (!server) {
        result = error + " - pick another port on the node";
        ok = false;
        return;
    }

    int maxCalls = std::max(1, node.paramInt("max_per_poll", 10));
    int rejected = 0, wrongPath = 0;
    for (int i = 0; i < maxCalls && !stopRequested_; ++i) {
        LoopbackRequest request;
        bool accepted = false;
        // The answer goes back before the flow runs: a webhook wants to know that
        // the call arrived, not to wait for an AI to think.
        bool got = server->waitForRequest(50, request, [&](const LoopbackRequest& call) {
            LoopbackReply answer;
            if (call.path != path) {
                answer.status = 404;
                answer.contentType = "text/plain; charset=utf-8";
                answer.body = "no such path";
                return answer;
            }
            if (!secret.empty()) {
                std::string offered = call.header("x-sla-token");
                if (offered.empty()) {
                    std::string authorization = call.header("authorization");
                    if (startsWithCI(authorization, "bearer ")) offered = trim(authorization.substr(7));
                }
                if (offered.empty()) {
                    auto it = call.query.find("token");
                    if (it != call.query.end()) offered = it->second;
                }
                if (offered != secret) {
                    answer.status = 401;
                    answer.contentType = "text/plain; charset=utf-8";
                    answer.body = "wrong or missing token";
                    return answer;
                }
            }
            accepted = true;
            answer.status = 200;
            answer.contentType = "application/json; charset=utf-8";
            answer.body = reply;
            return answer;
        });
        if (!got) break;
        if (!accepted) {
            if (request.path != path) ++wrongPath;
            else ++rejected;
            continue;
        }

        std::map<std::string, std::string> vars{
            {"webhook.method", request.method},
            {"webhook.path", request.path},
            {"webhook.body", request.body},
            {"webhook.received", nowIso()},
        };
        for (const auto& [name, value] : request.query) vars["webhook.query." + name] = value;
        try {
            json parsed = json::parse(request.body);
            jsonToVariables(parsed, "webhook.json", vars);
        } catch (const std::exception&) {
            // A form post or a plain text body is not an error; the body is there
            // for a filter to look at either way.
        }
        executeFlow(project, flow, node.id,
                    "webhook " + request.method + " " + request.path, vars);
        ++fired;
    }

    if (fired > 0) result = countOf(fired, "call") + " received";
    else if (rejected > 0) result = countOf(rejected, "call") + " refused - wrong token";
    else if (wrongPath > 0) result = countOf(wrongPath, "call") + " to another path, answered 404";
    else result = "listening on http://127.0.0.1:" + std::to_string(port) + path;
    if (rejected > 0) ok = false;
}

void Engine::pollHttp(const Project& project, const Flow& flow, const FlowNode& node,
                      const std::string& key, std::string& result, bool& ok, int& fired) {
    HttpRequest req;
    req.method = node.param("method", "GET");
    req.url = trim(node.param("url"));
    req.body = node.param("body");
    req.timeoutMs = std::max(1, node.paramInt("timeout_seconds", 30)) * 1000;
    req.insecure = node.paramBool("insecure_tls", false);
    for (const auto& line : splitLines(node.param("headers")))
        if (!trim(line).empty()) req.headers.push_back(trim(line));
    if (req.url.empty()) {
        result = "no URL is set on the trigger";
        ok = false;
        return;
    }

    HttpResponse res = httpRequest(req);
    if (!res.ok()) {
        result = res.failureReason();
        ok = false;
        return;
    }

    std::map<std::string, std::string> base{
        {"http.status", std::to_string(res.status)},
        {"http.response", res.body},
    };
    json parsed;
    bool isJson = true;
    try {
        parsed = json::parse(res.body);
        jsonToVariables(parsed, "http.json", base);
    } catch (const std::exception&) {
        isJson = false;
    }

    std::string itemsPath = trim(node.param("items_path"));
    if (itemsPath.empty()) {
        // No list: the answer as a whole is the event. Firing on every check would
        // turn a status endpoint into a run every two minutes, so the switch to
        // only react to a change matters here.
        if (node.paramBool("only_when_changed", false)) {
            bool changed = true;
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                auto it = lastHttpBody_.find(key);
                changed = it == lastHttpBody_.end() || it->second != res.body;
                lastHttpBody_[key] = res.body;
            }
            if (!changed) {
                result = "HTTP " + std::to_string(res.status) + ", unchanged";
                return;
            }
        }
        executeFlow(project, flow, node.id,
                    "HTTP " + std::to_string(res.status) + " from " + truncate(req.url, 50), base);
        ++fired;
        result = "HTTP " + std::to_string(res.status) + ", one run started";
        return;
    }

    if (!isJson) {
        result = "the answer is not JSON, so there is no list to read";
        ok = false;
        return;
    }
    json items;
    if (!jsonAtPath(parsed, itemsPath, items) || !items.is_array()) {
        result = "'" + itemsPath + "' is not a list in the answer";
        ok = false;
        return;
    }
    if (items.empty()) {
        result = "HTTP " + std::to_string(res.status) + ", the list is empty";
        return;
    }

    std::string uniqueField = trim(node.param("unique_field"));
    int maxItems = std::max(1, node.paramInt("max_items", 10));
    int skipped = 0;
    for (size_t i = 0; i < items.size() && fired < maxItems; ++i) {
        if (stopRequested_) break;
        const json& item = items[i];
        std::map<std::string, std::string> vars = base;
        jsonToVariables(item, "item", vars);
        vars["item.json"] = item.dump();
        vars["item.index"] = std::to_string(i + 1);

        if (!uniqueField.empty()) {
            json id;
            std::string idText;
            if (jsonAtPath(item, uniqueField, id)) idText = jsonValueToText(id);
            if (idText.empty()) idText = item.dump();   // no id: the item itself is the id
            std::string firstSeen;
            if (!rememberKey("item/" + key, idText, 0.0, 5000, firstSeen)) {
                ++skipped;
                continue;
            }
        }
        executeFlow(project, flow, node.id,
                    "item " + std::to_string(i + 1) + " of " + std::to_string(items.size()), vars);
        ++fired;
    }
    result = countOf((int)items.size(), "item") + ", handling " + std::to_string(fired) +
             (skipped > 0 ? " (" + std::to_string(skipped) + " already handled)" : "");
}

void Engine::pollFolder(const Project& project, const Flow& flow, const FlowNode& node,
                        const std::string& key, std::string& result, bool& ok, int& fired) {
    std::string directory = trim(node.param("directory"));
    std::vector<FileEntry> files;
    std::string error;
    if (!listFiles(directory, files, error)) {
        result = error;
        ok = false;
        return;
    }

    std::vector<std::string> patterns = parseList(node.param("patterns"));
    bool watchChanges = node.param("on", "new files") != "new files";
    int maxFiles = std::max(1, node.paramInt("max_per_poll", 5));
    bool readContent = node.paramBool("read_content", true);
    long long maxBytes = std::max(0, node.paramInt("max_bytes", 262144));

    int matching = 0, skipped = 0;
    for (const auto& file : files) {
        if (stopRequested_) break;
        if (!patterns.empty()) {
            bool matched = false;
            for (const auto& pattern : patterns)
                if (globMatch(pattern, file.name)) matched = true;
            if (!matched) continue;
        }
        ++matching;
        if (fired >= maxFiles) continue;

        // Watching for changes means the version is part of the identity; watching
        // for new files means the name alone is.
        std::string identity = watchChanges ? file.path + "|" + std::to_string(file.modified) + "|" +
                                                  std::to_string(file.size)
                                            : file.path;
        std::string firstSeen;
        if (!rememberKey("file/" + key, identity, 0.0, 5000, firstSeen)) {
            ++skipped;
            continue;
        }

        std::map<std::string, std::string> vars{
            {"file.path", file.path},
            {"file.name", file.name},
            {"file.size", std::to_string(file.size)},
            {"file.modified", formatTimestamp((std::time_t)file.modified)},
        };
        if (readContent) {
            std::string content;
            if (file.size <= maxBytes && readFile(file.path, content)) vars["file.content"] = content;
            else if (file.size > maxBytes)
                vars["file.content"] = "";   // too big on purpose, not missing by accident
        }
        executeFlow(project, flow, node.id, "file " + file.name, vars);
        ++fired;
    }

    if (fired > 0) result = countOf(fired, "new file") + " in " + directory;
    else if (matching == 0) result = "no matching file in the folder";
    else result = countOf(matching, "file") + ", nothing new" +
                  (skipped > 0 ? " (" + std::to_string(skipped) + " already handled)" : "");
}

// ------------------------------------------------------------------ run flow
void Engine::executeFlow(const Project& project, const Flow& flow, int startNodeId,
                         const std::string& triggerLabel,
                         std::map<std::string, std::string> vars) {
    Config cfg = configSnapshot();

    FlowRun proto;
    proto.projectId = project.id;
    proto.projectName = project.name;
    proto.flowId = flow.id;
    proto.flowName = flow.name;
    proto.triggerLabel = triggerLabel;
    proto.dryRun = cfg.settings.dryRun;
    proto.vars = vars;
    std::string runId = beginRun(proto);

    activeRuns_ += 1;
    std::string error, resolution;
    RunStatus status = RunStatus::Failed;
    try {
        Executor executor(*this, cfg, project, flow, runId, cfg.settings.dryRun);
        status = executor.execute(startNodeId, std::move(vars), error, resolution);
    } catch (const std::exception& e) {
        error = std::string("internal error: ") + e.what();
    } catch (...) {
        error = "internal error";
    }
    activeRuns_ -= 1;

    finishRun(runId, status, error, resolution);
    if (status == RunStatus::Failed) {
        reportProblem("run", project.name + " / " + flow.name + " failed",
                      error + (triggerLabel.empty() ? "" : "\nTrigger: " + triggerLabel), project.id,
                      runId);
    }
}

void Engine::runManually(const std::string& projectId, const std::string& flowId, int triggerNodeId) {
    enqueue([this, projectId, flowId, triggerNodeId] {
        Config cfg = configSnapshot();
        Project* project = cfg.findProject(projectId);
        Flow* flow = project ? project->findFlow(flowId) : nullptr;
        if (!project || !flow) {
            SB_LOG_WARN(kSrc, "manual run requested for a flow that no longer exists");
            return;
        }
        const FlowNode* node = flow->findNode(triggerNodeId);
        if (!node) {
            SB_LOG_WARN(kSrc, "manual run requested for a trigger that no longer exists");
            return;
        }
        std::string key = triggerKey(projectId, flowId, triggerNodeId);

        std::map<std::string, std::string> vars;
        if (node->type == "trigger.manual") {
            vars = parseKeyValueLines(node->param("sample_payload"));
        } else if (node->type == "trigger.schedule") {
            vars["tick.time"] = nowIso();
        } else if (node->type == "trigger.email") {
            // A hand-started mail trigger fetches one message so the operator
            // can watch the real flow instead of a made-up payload.
            const Connection* conn = cfg.findConnection(node->param("connection"));
            if (conn) {
                EmailFetchResult fetch = EmailService::fetch(
                    *conn, node->param("folder", "INBOX"), node->paramBool("unseen_only", true), 1, {});
                if (!fetch.ok) {
                    reportProblem("trigger", project->name + ": test run could not read the mailbox",
                                  fetch.error, project->id, {}, key);
                    return;
                }
                if (fetch.messages.empty()) {
                    SB_LOG_INFO(kSrc, "test run: the mailbox has no message to work with");
                    reportProblem("trigger", project->name + ": nothing to test with",
                                  "The mailbox has no matching message right now.", project->id, {},
                                  key);
                    return;
                }
                const EmailMessage& msg = fetch.messages.front();
                vars = {{"email.uid", msg.uid},         {"email.from", msg.from},
                        {"email.from_name", msg.fromName}, {"email.to", msg.to},
                        {"email.subject", msg.subject}, {"email.body", msg.body},
                        {"email.date", msg.date},       {"email.message_id", msg.messageId}};
            }
        } else if (node->type == "trigger.slack") {
            // Same idea as the mail trigger: work with the newest real message
            // instead of a made-up one.
            const Connection* conn = cfg.findConnection(node->param("connection"));
            if (conn) {
                SlackFetchResult fetch = SlackService::fetch(
                    *conn, node->param("channel"), {}, 5, node->paramBool("ignore_bots", true));
                if (!fetch.ok) {
                    reportProblem("trigger", project->name + ": test run could not read the channel",
                                  fetch.error, project->id, {}, key);
                    return;
                }
                if (fetch.messages.empty()) {
                    reportProblem("trigger", project->name + ": nothing to test with",
                                  "There is no recent message in #" + fetch.channelName +
                                      " to work with.",
                                  project->id, {}, key);
                    return;
                }
                vars = slackVars(fetch, fetch.messages.back());
            }
        } else if (node->type == "trigger.webhook") {
            // Nobody can be asked to curl the port while the dialog is open, so a
            // test run works with a payload that looks like the real thing.
            vars = {{"webhook.method", "POST"},
                    {"webhook.path", node->param("path", "/sla")},
                    {"webhook.received", nowIso()},
                    {"webhook.body", "{\"id\":\"TEST-1\",\"priority\":\"P1\",\"summary\":\"Test "
                                     "call from SLA Buddy\"}"}};
            try {
                jsonToVariables(json::parse(vars["webhook.body"]), "webhook.json", vars);
            } catch (const std::exception&) {
            }
        } else if (node->type == "trigger.http") {
            HttpRequest req;
            req.method = node->param("method", "GET");
            req.url = trim(node->param("url"));
            req.body = node->param("body");
            req.timeoutMs = std::max(1, node->paramInt("timeout_seconds", 30)) * 1000;
            req.insecure = node->paramBool("insecure_tls", false);
            for (const auto& line : splitLines(node->param("headers")))
                if (!trim(line).empty()) req.headers.push_back(trim(line));
            HttpResponse res = httpRequest(req);
            if (!res.ok()) {
                reportProblem("trigger", project->name + ": the test call failed",
                              res.failureReason(), project->id, {}, key);
                return;
            }
            vars["http.status"] = std::to_string(res.status);
            vars["http.response"] = res.body;
            try {
                json parsed = json::parse(res.body);
                jsonToVariables(parsed, "http.json", vars);
                json items;
                std::string itemsPath = trim(node->param("items_path"));
                if (!itemsPath.empty() && jsonAtPath(parsed, itemsPath, items) &&
                    items.is_array() && !items.empty()) {
                    jsonToVariables(items[0], "item", vars);
                    vars["item.json"] = items[0].dump();
                    vars["item.index"] = "1";
                }
            } catch (const std::exception&) {
            }
        } else if (node->type == "trigger.file") {
            std::vector<FileEntry> files;
            std::string error;
            if (!listFiles(trim(node->param("directory")), files, error)) {
                reportProblem("trigger", project->name + ": the folder could not be read", error,
                              project->id, {}, key);
                return;
            }
            std::vector<std::string> patterns = parseList(node->param("patterns"));
            const FileEntry* newest = nullptr;
            for (const auto& file : files) {
                bool matched = patterns.empty();
                for (const auto& pattern : patterns)
                    if (globMatch(pattern, file.name)) matched = true;
                if (!matched) continue;
                if (!newest || file.modified > newest->modified) newest = &file;
            }
            if (!newest) {
                reportProblem("trigger", project->name + ": nothing to test with",
                              "No matching file in that folder right now.", project->id, {}, key);
                return;
            }
            vars = {{"file.path", newest->path},
                    {"file.name", newest->name},
                    {"file.size", std::to_string(newest->size)},
                    {"file.modified", formatTimestamp((std::time_t)newest->modified)}};
            std::string content;
            if (node->paramBool("read_content", true) &&
                newest->size <= std::max(0, node->paramInt("max_bytes", 262144)) &&
                readFile(newest->path, content))
                vars["file.content"] = content;
        } else if (node->type == "trigger.sql") {
            const Connection* conn = cfg.findConnection(node->param("connection"));
            if (conn) {
                SqlResult query = SqlService::query(*conn, node->param("query"));
                if (!query.ok) {
                    reportProblem("trigger", project->name + ": test query failed", query.error,
                                  project->id, {}, key);
                    return;
                }
                if (!query.rows.empty()) {
                    for (const auto& [column, value] : query.rowMap(0)) vars["row." + column] = value;
                    vars["row.json"] = query.rowJson(0);
                }
            }
        }
        executeFlow(*project, *flow, triggerNodeId, "manual test run", vars);
    });
}

// -------------------------------------------------------------- run recording
std::string Engine::beginRun(FlowRun proto) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    proto.id = newId("run");
    proto.startedAt = nowIso();
    proto.status = RunStatus::Running;
    runs_.push_front(proto);
    while ((int)runs_.size() > maxRunHistory_) runs_.pop_back();
    stats_.runsTotal += 1;
    lastActivityMono_ = monoNow();
    return proto.id;
}

int Engine::beginStep(const std::string& runId, RunStep step) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    for (auto& run : runs_) {
        if (run.id != runId) continue;
        step.time = clockHM();
        step.status = StepStatus::Running;
        run.steps.push_back(std::move(step));
        lastActivityMono_ = monoNow();
        return (int)run.steps.size() - 1;
    }
    return -1;
}

void Engine::finishStep(const std::string& runId, int stepIndex, StepStatus status,
                        const std::string& summary, const std::string& detail,
                        const std::string& outputTaken, double seconds) {
    if (stepIndex < 0) return;
    std::lock_guard<std::mutex> lock(stateMutex_);
    for (auto& run : runs_) {
        if (run.id != runId) continue;
        if (stepIndex >= (int)run.steps.size()) return;
        RunStep& step = run.steps[(size_t)stepIndex];
        step.status = status;
        step.summary = summary;
        step.detail = detail;
        step.outputTaken = outputTaken;
        step.seconds = seconds;
        lastActivityMono_ = monoNow();
        return;
    }
}

void Engine::setRunVars(const std::string& runId, const std::map<std::string, std::string>& vars) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    for (auto& run : runs_)
        if (run.id == runId) {
            run.vars = vars;
            return;
        }
}

void Engine::finishRun(const std::string& runId, RunStatus status, const std::string& error,
                       const std::string& resolution) {
    FlowRun finished;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        for (auto& run : runs_) {
            if (run.id != runId) continue;
            run.status = status;
            run.error = error;
            run.resolution = resolution;
            double total = 0.0;
            for (const auto& step : run.steps) total += step.seconds;
            run.seconds = total;
            if (status == RunStatus::Failed) stats_.runsFailed += 1;
            else stats_.runsOk += 1;
            lastActivityMono_ = monoNow();
            finished = run;
            found = true;
            break;
        }
    }
    // Written outside the lock: the UI must not wait for the disk.
    if (found) persistRun(finished);
}

// ---------------------------------------------------------- run history file
void Engine::loadRunHistory() {
    std::string text;
    if (!readFile(runsFile(), text)) return;

    std::vector<FlowRun> stored;
    int lines = 0;
    for (const auto& line : splitLines(text)) {
        if (trim(line).empty()) continue;
        ++lines;
        FlowRun run;
        try {
            if (runFromJson(json::parse(line), run)) stored.push_back(std::move(run));
        } catch (const std::exception&) {
            // One damaged line must not cost the whole history.
        }
    }
    runsFileLines_ = lines;

    // The file is oldest first; runs_ is newest first and capped.
    int keep = std::min<int>(maxRunHistory_, (int)stored.size());
    std::lock_guard<std::mutex> lock(stateMutex_);
    for (size_t i = stored.size() - (size_t)keep; i < stored.size(); ++i)
        runs_.push_front(std::move(stored[i]));
    if (keep > 0)
        SB_LOG_INFO(kSrc, "restored " + countOf((int)keep, "run") + " from an earlier session");
}

void Engine::persistRun(const FlowRun& run) {
    std::string line;
    try {
        line = runToJsonLine(run);
    } catch (const std::exception& e) {
        SB_LOG_WARN(kSrc, std::string("could not record the run: ") + e.what());
        return;
    }

    std::lock_guard<std::mutex> lock(runsFileMutex_);
    ensureDir(configDir());
    if (!appendLine(runsFile(), line)) {
        SB_LOG_WARN(kSrc, "could not write to " + runsFile());
        return;
    }
    if (++runsFileLines_ >= kRunFileTrimAt) trimRunHistoryFile();
}

void Engine::trimRunHistoryFile() {
    std::string text;
    if (!readFile(runsFile(), text)) return;
    std::vector<std::string> lines;
    for (const auto& line : splitLines(text))
        if (!trim(line).empty()) lines.push_back(line);
    if ((int)lines.size() <= kRunFileMaxLines) {
        runsFileLines_ = (int)lines.size();
        return;
    }
    lines.erase(lines.begin(), lines.end() - kRunFileMaxLines);
    std::string out;
    for (const auto& line : lines) {
        out += line;
        out += "\n";
    }
    if (writeFile(runsFile(), out)) runsFileLines_ = (int)lines.size();
}

// -------------------------------------------------------------------- alerts
void Engine::reportProblem(const std::string& source, const std::string& message,
                           const std::string& detail, const std::string& projectId,
                           const std::string& runId, const std::string& triggerKey) {
    Problem problem;
    problem.id = newId("prob");
    problem.time = nowIso();
    problem.source = source;
    problem.message = message;
    problem.detail = detail;
    problem.projectId = projectId;
    problem.runId = runId;
    problem.triggerKey = triggerKey;

    Config cfg = configSnapshot();
    Project* project = cfg.findProject(projectId);
    problem.projectName = project ? project->name : "";

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        problems_.insert(problems_.begin(), problem);
        while (problems_.size() > 60) problems_.pop_back();
    }
    SB_LOG_ERROR(kSrc, message + (detail.empty() ? "" : " - " + truncate(detail, 300)));

    if (project && project->alert.enabled && project->alert.onError)
        enqueue([this, problem, projectId] { deliverAlert(problem, projectId); });
}

void Engine::deliverAlert(const Problem& problem, const std::string& projectId) {
    Config cfg = configSnapshot();
    Project* project = cfg.findProject(projectId);
    if (!project) return;
    const Connection* conn = cfg.findConnection(project->alert.connectionId);
    std::string note;

    if (!conn) {
        note = "no alert channel configured";
    } else {
        // Do not hammer a channel when the same failure repeats every minute.
        std::string dedupeKey = projectId + "|" + problem.message;
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            auto it = lastAlertAt_.find(dedupeKey);
            if (it != lastAlertAt_.end() && monoNow() - it->second < kAlertDedupeSeconds) {
                note = "suppressed (same problem was reported " +
                       humanDuration(monoNow() - it->second) + " ago)";
            } else {
                lastAlertAt_[dedupeKey] = monoNow();
            }
        }

        if (note.empty()) {
            std::string body = "SLA Buddy problem\n\nProject: " + project->name + "\n" +
                               problem.message + "\n\n" + problem.detail +
                               "\n\nTime: " + problem.time;
            std::string error;
            bool sent = false;
            if (conn->kind == ServiceKind::Slack) {
                std::string text = ":rotating_light: *SLA Buddy problem* - " + project->name +
                                   "\n*" + problem.message + "*\n```" +
                                   truncate(problem.detail, 1500) + "```";
                sent = SlackService::post(*conn, project->alert.target, text, {}, error);
            } else if (conn->kind == ServiceKind::Email) {
                sent = EmailService::send(*conn, project->alert.target,
                                          "[SLA Buddy] " + truncate(problem.message, 120), body, {},
                                          error);
            } else {
                error = "alerts can only be sent through a Slack or e-mail connection";
            }
            note = sent ? ("sent via " + conn->name) : ("could not alert: " + error);
            if (!sent) SB_LOG_ERROR(kSrc, note);
        }
    }

    std::lock_guard<std::mutex> lock(stateMutex_);
    for (auto& p : problems_)
        if (p.id == problem.id) {
            p.alertSent = note.rfind("sent via", 0) == 0;
            p.alertNote = note;
            return;
        }
}

void Engine::sendTestAlert(const std::string& projectId) {
    enqueue([this, projectId] {
        Problem problem;
        problem.id = newId("prob");
        problem.time = nowIso();
        problem.source = "alert";
        problem.message = "Test alert from SLA Buddy";
        problem.detail = "If you can read this, the alert channel works.";
        problem.projectId = projectId;
        Config cfg = configSnapshot();
        Project* project = cfg.findProject(projectId);
        problem.projectName = project ? project->name : "";
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            problems_.insert(problems_.begin(), problem);
        }
        // A test alert must not be swallowed by the repeat filter.
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            lastAlertAt_.erase(projectId + "|" + problem.message);
        }
        deliverAlert(problem, projectId);
    });
}

// ------------------------------------------------------------------ snapshots
std::vector<FlowRun> Engine::runs() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return {runs_.begin(), runs_.end()};
}

bool Engine::run(const std::string& runId, FlowRun& out) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    for (const auto& run : runs_)
        if (run.id == runId) {
            out = run;
            return true;
        }
    return false;
}

std::vector<TriggerState> Engine::triggers() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    std::vector<TriggerState> out;
    out.reserve(triggers_.size());
    for (const auto& [key, state] : triggers_) out.push_back(state);
    std::sort(out.begin(), out.end(), [](const TriggerState& a, const TriggerState& b) {
        if (a.projectName != b.projectName) return a.projectName < b.projectName;
        if (a.flowName != b.flowName) return a.flowName < b.flowName;
        return a.nodeId < b.nodeId;
    });
    return out;
}

std::vector<Problem> Engine::problems() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return problems_;
}

EngineStats Engine::stats() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    EngineStats out = stats_;
    out.watching = watching_;
    out.activeRuns = activeRuns_;
    out.uptimeSeconds = watching_ ? monoNow() - startedMono_ : 0.0;
    out.lastActivitySeconds = monoNow() - lastActivityMono_;
    // Silence is only worth reporting while something is supposed to be checking.
    if (!watching_) out.stuckTriggers = 0;
    return out;
}

void Engine::clearProblems() {
    std::lock_guard<std::mutex> lock(stateMutex_);
    problems_.clear();
}

void Engine::dismissProblem(const std::string& problemId) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    problems_.erase(std::remove_if(problems_.begin(), problems_.end(),
                                   [&](const Problem& p) { return p.id == problemId; }),
                    problems_.end());
}

void Engine::clearRuns() {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        runs_.clear();
        stats_.runsTotal = stats_.runsOk = stats_.runsFailed = 0;
    }
    // "Clear history" has to mean the file too, or it comes back on restart.
    std::lock_guard<std::mutex> lock(runsFileMutex_);
    removeFile(runsFile());
    runsFileLines_ = 0;
}

} // namespace sb
