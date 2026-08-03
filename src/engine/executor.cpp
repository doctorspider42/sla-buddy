#include "engine/executor.h"

#include <algorithm>
#include <chrono>
#include <regex>
#include <thread>

#include <json.hpp>

#include "core/http.h"
#include "core/jsonvars.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/process.h"
#include "core/schedule.h"
#include "core/strutil.h"
#include "model/nodespec.h"
#include "services/ai_service.h"
#include "services/email_service.h"
#include "services/slack_service.h"
#include "services/sql_service.h"

using nlohmann::json;

namespace sb {
namespace {

constexpr const char* kSrc = "flow";

double numberOf(const std::string& s, bool& ok) {
    try {
        size_t used = 0;
        double v = std::stod(trim(s), &used);
        ok = used > 0;
        return v;
    } catch (...) {
        ok = false;
        return 0.0;
    }
}

} // namespace

Executor::Executor(Engine& engine, Config config, Project project, Flow flow, std::string runId,
                   bool dryRun)
    : engine_(engine),
      config_(std::move(config)),
      project_(std::move(project)),
      flow_(std::move(flow)),
      runId_(std::move(runId)),
      dryRun_(dryRun) {}

RunStatus Executor::execute(int startNodeId, std::map<std::string, std::string> vars,
                            std::string& error, std::string& resolution) {
    vars_ = std::move(vars);
    vars_["run.id"] = runId_;
    vars_["project.name"] = project_.name;
    vars_["flow.name"] = flow_.name;
    vars_["now"] = nowIso();

    const FlowNode* trigger = flow_.findNode(startNodeId);
    if (!trigger) {
        error = "the trigger node is gone";
        return RunStatus::Failed;
    }

    // The trigger itself is the first entry in the timeline: it makes the run
    // readable without having to know the graph.
    RunStep step;
    step.nodeId = trigger->id;
    step.nodeType = trigger->type;
    step.nodeTitle = trigger->title;
    int index = engine_.beginStep(runId_, step);
    std::string detail;
    for (const auto& [key, value] : vars_)
        detail += key + " = " + truncate(value, 300) + "\n";
    engine_.finishStep(runId_, index, StepStatus::Ok, "triggered", detail,
                       nodeOutputs(*trigger).empty() ? "" : nodeOutputs(*trigger)[0], 0.0);

    for (int target : flow_.targets(trigger->id, 0)) walk(target, 0);

    engine_.setRunVars(runId_, vars_);
    error = error_;
    resolution = resolution_;
    if (status_ == RunStatus::Running) status_ = RunStatus::Success;
    return status_;
}

void Executor::walk(int nodeId, int depth) {
    if (depth > 64 || stepBudget_ <= 0 || engine_.stopping()) {
        if (stepBudget_ <= 0 && error_.empty()) {
            error_ = "the flow ran more than 200 steps - is there a loop in the graph?";
            status_ = RunStatus::Failed;
        }
        return;
    }
    const FlowNode* node = flow_.findNode(nodeId);
    if (!node) return;
    --stepBudget_;

    RunStep step;
    step.nodeId = node->id;
    step.nodeType = node->type;
    step.nodeTitle = node->title;
    int stepIndex = engine_.beginStep(runId_, step);

    const NodeSpec* spec = findNodeSpec(node->type);
    int retries = (spec && spec->canRetry) ? std::max(0, node->paramInt("retries", 0)) : 0;
    double retryDelay = std::max(0, node->paramInt("retry_delay_seconds", 10));

    double started = monoNow();
    NodeOutcome outcome;
    int attempts = 0;
    for (;;) {
        ++attempts;
        try {
            outcome = runNode(*node);
        } catch (const std::exception& e) {
            outcome = NodeOutcome();
            outcome.ok = false;
            outcome.error = std::string("internal error: ") + e.what();
        }
        if (outcome.ok || attempts > retries || engine_.stopping()) break;
        SB_LOG_WARN(kSrc, node->title + " failed (" + outcome.error + ") - trying again in " +
                              humanDuration(retryDelay));
        if (!interruptibleWait(retryDelay)) break;
        // A retry starts from a clean outcome; the previous attempt's summary
        // must not survive into it.
        outcome = NodeOutcome();
    }
    double elapsed = monoNow() - started;

    std::vector<std::string> outputs = nodeOutputs(*node);
    int errorPin = (spec && spec->canFail) ? (int)outputs.size() - 1 : -1;
    // A run that only worked on the third try is still worth knowing about, and a
    // failure has to say that retrying did not help.
    if (attempts > 1) {
        std::string note = countOf(attempts, "try", "tries");
        if (outcome.ok) outcome.summary += " (after " + note + ")";
        else outcome.error += " - gave up after " + note;
    }

    if (!outcome.ok) {
        // A wired "on error" output turns a failure into a handled branch.
        bool handled = errorPin >= 0 && !flow_.targets(node->id, errorPin).empty();
        engine_.finishStep(runId_, stepIndex, StepStatus::Failed,
                           outcome.error.empty() ? "failed" : outcome.error, outcome.detail,
                           handled ? outputs[(size_t)errorPin] : std::string(), elapsed);
        setVar("error.message", outcome.error);
        setVar("error.node", node->title);
        if (!handled) {
            status_ = RunStatus::Failed;
            if (error_.empty())
                error_ = node->title + ": " + (outcome.error.empty() ? "failed" : outcome.error);
            return;
        }
        for (int target : flow_.targets(node->id, errorPin)) walk(target, depth + 1);
        return;
    }

    std::string pinLabel;
    if (outcome.followPin && outcome.pin >= 0 && outcome.pin < (int)outputs.size())
        pinLabel = outputs[(size_t)outcome.pin];

    StepStatus stepStatus = StepStatus::Ok;
    if (outcome.stopBranch) stepStatus = StepStatus::Skipped;
    else if (dryRun_ && spec && spec->dangerous) stepStatus = StepStatus::DryRun;
    engine_.finishStep(runId_, stepIndex, stepStatus, outcome.summary, outcome.detail, pinLabel,
                       elapsed);
    engine_.setRunVars(runId_, vars_);

    if (!outcome.followPin) return;

    std::vector<int> targets = flow_.targets(node->id, outcome.pin);
    if (targets.empty() && outcome.stopBranch && status_ == RunStatus::Running)
        status_ = RunStatus::Filtered;
    for (int target : targets) walk(target, depth + 1);
}

std::string Executor::expand(const std::string& text) const {
    return expandTemplate(text, [this](const std::string& key, std::string& out) {
        auto it = vars_.find(key);
        if (it == vars_.end()) return false;
        out = it->second;
        return true;
    });
}

void Executor::setVar(const std::string& name, const std::string& value) {
    std::string key = trim(name);
    if (key.empty()) return;
    vars_[key] = value;
}

const Connection* Executor::connectionFor(const FlowNode& node, ServiceKind* kindOut) const {
    const Connection* conn = config_.findConnection(node.param("connection"));
    if (conn && kindOut) *kindOut = conn->kind;
    return conn;
}

bool Executor::interruptibleWait(double seconds) {
    int slices = (int)(std::max(0.0, seconds) * 10.0);
    for (int i = 0; i < slices; ++i) {
        if (engine_.stopping()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return !engine_.stopping();
}

// ------------------------------------------------------------------ dispatch
Executor::NodeOutcome Executor::runNode(const FlowNode& node) {
    if (node.type == "filter.sender" || node.type == "filter.subject" || node.type == "filter.field")
        return runFilter(node);
    if (node.type == "filter.business_hours") return runBusinessHours(node);
    if (node.type == "ai.process") return runAiProcess(node);
    if (node.type == "ai.choice") return runAiChoice(node);
    if (node.type == "ai.extract") return runAiExtract(node);
    if (node.type == "ai.agent") return runAiAgent(node);
    if (node.type == "action.send_email") return runSendEmail(node);
    if (node.type == "action.slack") return runSlack(node);
    if (node.type == "action.slack_react") return runSlackReact(node);
    if (node.type == "action.slack_update") return runSlackUpdate(node);
    if (node.type == "action.sql") return runSql(node);
    if (node.type == "action.http") return runHttp(node);
    if (node.type == "action.command") return runCommand(node);
    if (node.type == "action.file") return runWriteFile(node);
    if (node.type == "control.route") return runRoute(node);
    if (node.type == "control.dedupe") return runDedupe(node);
    if (node.type == "control.parse_json") return runParseJson(node);
    if (node.type == "action.resolve" || node.type == "action.note" ||
        node.type == "control.set_var" || node.type == "control.delay" ||
        node.type == "control.fail" || node.type == "control.stop")
        return runControl(node);

    NodeOutcome out;
    out.ok = false;
    out.error = "unknown node type '" + node.type + "'";
    return out;
}

// ------------------------------------------------------------------- filters
Executor::NodeOutcome Executor::runFilter(const FlowNode& node) {
    NodeOutcome out;
    std::string left = expand(node.param("field"));
    bool matched = false;
    std::string how;

    if (node.type == "filter.field") {
        std::string op = toLower(node.param("operator", "contains"));
        std::string right = expand(node.param("value"));
        bool cs = node.paramBool("case_sensitive", false);
        // One place decides what "the same" means, so every operator below obeys
        // the case-sensitive switch instead of half of them ignoring it.
        auto same = [cs](const std::string& a, const std::string& b) {
            return cs ? trim(a) == trim(b) : equalsCI(trim(a), trim(b));
        };
        auto has = [cs](const std::string& haystack, const std::string& needle) {
            return cs ? haystack.find(needle) != std::string::npos : containsCI(haystack, needle);
        };
        auto beginsWith = [cs](const std::string& s, const std::string& prefix) {
            if (prefix.size() > s.size()) return false;
            return cs ? s.compare(0, prefix.size(), prefix) == 0 : startsWithCI(s, prefix);
        };

        if (op == "contains") matched = has(left, right);
        else if (op == "not contains") matched = !has(left, right);
        else if (op == "equals") matched = same(left, right);
        else if (op == "not equals") matched = !same(left, right);
        else if (op == "starts with") matched = beginsWith(trim(left), trim(right));
        else if (op == "ends with") {
            std::string l = trim(left), r = trim(right);
            matched = r.size() <= l.size() &&
                      same(l.substr(l.size() - std::min(r.size(), l.size())), r);
        } else if (op == "glob") matched = globMatch(right, left);
        else if (op == "is empty") matched = trim(left).empty();
        else if (op == "is not empty") matched = !trim(left).empty();
        else if (op == "one of" || op == "none of") {
            bool found = false;
            std::string which;
            for (const auto& candidate : parseList(right)) {
                if (!globMatch(candidate, left)) continue;
                found = true;
                which = candidate;
                break;
            }
            matched = (op == "one of") ? found : !found;
            how = op + (found ? " - matched '" + which + "'" : " - matched nothing");
        } else if (op == "regex") {
            try {
                auto flags = std::regex::ECMAScript;
                if (!cs) flags |= std::regex::icase;
                std::regex re(right, flags);
                std::smatch found;
                matched = std::regex_search(left, found, re);
                std::string captureVar = trim(node.param("capture_var"));
                if (matched && !captureVar.empty())
                    setVar(captureVar, found.size() > 1 ? found[1].str() : found[0].str());
            } catch (const std::regex_error& e) {
                out.ok = false;
                out.error = std::string("the regular expression is invalid: ") + e.what();
                return out;
            }
        } else if (op.rfind("number", 0) == 0 || op.rfind("older than", 0) == 0 ||
                   op.rfind("newer than", 0) == 0) {
            bool lok = false, rok = false;
            double lv = numberOf(left, lok), rv = numberOf(right, rok);
            if (op.rfind("older than", 0) == 0 || op.rfind("newer than", 0) == 0) {
                // The left side is a timestamp here, not a number: an SLA question
                // is "has this been open for more than four hours".
                double hoursAgo = 0.0;
                if (!hoursSinceTimestamp(left, hoursAgo)) {
                    out.ok = false;
                    out.error = "'" + truncate(left, 40) + "' is not a date or time this can read";
                    return out;
                }
                lv = hoursAgo;
                lok = true;
                matched = (op.rfind("older than", 0) == 0) ? lv > rv : lv < rv;
                how = op + " " + truncate(right, 20) + " (" + humanDuration(hoursAgo * 3600.0) +
                      " ago)";
            }
            if (!lok || !rok) {
                out.ok = false;
                out.error = "'" + truncate(left, 40) + "' and '" + truncate(right, 40) +
                            "' are not both numbers";
                return out;
            }
            if (how.empty()) {
                if (op == "number >") matched = lv > rv;
                else if (op == "number <") matched = lv < rv;
                else if (op == "number >=") matched = lv >= rv;
                else if (op == "number <=") matched = lv <= rv;
                else if (op == "number ==") matched = lv == rv;
            }
        }
        if (how.empty()) how = op + " '" + truncate(right, 60) + "'";
    } else {
        std::vector<std::string> patterns = parseList(node.param("patterns"));
        if (patterns.empty()) {
            matched = true;
            how = "no patterns defined - everything passes";
        } else {
            for (const auto& p : patterns) {
                if (globMatch(p, left)) {
                    matched = true;
                    how = "matches '" + p + "'";
                    break;
                }
            }
            if (!matched) how = "matches none of the " + countOf((int)patterns.size(), "pattern");
        }
        if (node.paramBool("invert", false)) {
            matched = !matched;
            how += " (inverted)";
        }
    }

    out.pin = matched ? 0 : 1;
    out.stopBranch = !matched;
    out.summary = std::string(matched ? "passed: " : "blocked: ") + how;
    out.detail = "value: " + truncate(left, 1000);
    return out;
}

Executor::NodeOutcome Executor::runBusinessHours(const FlowNode& node) {
    NodeOutcome out;
    DayMask days = parseDays(node.param("days", "Mon-Fri"));
    int from = 0, to = 0;
    if (!parseTimeOfDay(node.param("from", "09:00"), from) ||
        !parseTimeOfDay(node.param("to", "17:00"), to)) {
        out.ok = false;
        out.error = "the working hours are not two times of day (use 09:00 and 17:00)";
        return out;
    }
    if (!days.any()) {
        out.ok = false;
        out.error = "no working day is set, so nothing would ever be inside working hours";
        return out;
    }

    std::time_t now = std::time(nullptr);
    bool inside = withinDailyWindow(from, to, days, now);
    int minutesNow = 0, weekday = 0;
    localClock(now, minutesNow, weekday);
    out.pin = inside ? 0 : 1;
    out.summary = std::string(inside ? "inside " : "outside ") + days.label() + " " +
                  formatTimeOfDay(from) + "-" + formatTimeOfDay(to) + " (now " +
                  formatTimeOfDay(minutesNow) + ")";
    return out;
}

// ------------------------------------------------------------------------ AI
Executor::NodeOutcome Executor::runAiProcess(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no AI service is selected on this node";
        return out;
    }

    AiRequest req;
    req.system = expand(node.param("system"));
    req.prompt = expand(node.param("prompt"));
    req.modelOverride = node.param("model");
    req.timeoutMs = std::max(5, node.paramInt("timeout_seconds", 120)) * 1000;
    if (trim(req.prompt).empty()) {
        out.ok = false;
        out.error = "the prompt is empty";
        return out;
    }

    AiResponse res = AiService::complete(*conn, req);
    if (!res.ok) {
        out.ok = false;
        out.error = res.error;
        out.detail = "prompt:\n" + truncate(req.prompt, 2000);
        return out;
    }
    std::string varName = node.param("output_var", "ai.result");
    setVar(varName, res.text);
    out.summary = "answered via " + conn->name +
                  (res.model.empty() ? "" : " (" + res.model + ")") + " -> {{" + varName + "}}";
    out.detail = "prompt:\n" + truncate(req.prompt, 2000) + "\n\nanswer:\n" + truncate(res.text, 4000);
    return out;
}

Executor::NodeOutcome Executor::runAiChoice(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no AI service is selected on this node";
        return out;
    }
    std::vector<std::string> choices;
    for (const auto& c : node.choices)
        if (!trim(c).empty()) choices.push_back(trim(c));
    if (choices.empty()) {
        out.ok = false;
        out.error = "this decision node has no choices - add at least two";
        return out;
    }

    AiRequest req;
    req.system = expand(node.param("system"));
    req.prompt = expand(node.param("prompt"));
    req.modelOverride = node.param("model");
    req.timeoutMs = std::max(5, node.paramInt("timeout_seconds", 120)) * 1000;

    AiDecision decision = AiService::decide(*conn, req, choices);
    if (!decision.ok) {
        // A configured fallback keeps the SLA moving even when the model
        // answers something unexpected.
        std::string fallback = trim(node.param("default_choice"));
        int fallbackIndex = -1;
        for (size_t i = 0; i < choices.size(); ++i)
            if (equalsCI(choices[i], fallback)) fallbackIndex = (int)i;
        if (fallbackIndex < 0) {
            out.ok = false;
            out.error = decision.error;
            out.detail = "prompt:\n" + truncate(req.prompt, 2000) +
                         (decision.rawAnswer.empty() ? ""
                                                     : "\n\nanswer:\n" + truncate(decision.rawAnswer, 2000));
            return out;
        }
        setVar(node.param("output_var", "ai.decision"), choices[(size_t)fallbackIndex]);
        setVar(node.param("reason_var", "ai.reason"), "fallback: " + decision.error);
        out.pin = fallbackIndex;
        out.summary = "fell back to '" + choices[(size_t)fallbackIndex] + "' (" + decision.error + ")";
        out.detail = decision.rawAnswer;
        return out;
    }

    setVar(node.param("output_var", "ai.decision"), decision.choice);
    setVar(node.param("reason_var", "ai.reason"), decision.reason);
    out.pin = decision.index;
    out.summary = "decided: " + decision.choice;
    out.detail = "prompt:\n" + truncate(req.prompt, 2000) + "\n\nanswer:\n" +
                 truncate(decision.rawAnswer, 2000) +
                 (decision.reason.empty() ? "" : "\n\nreason: " + decision.reason);
    return out;
}

Executor::NodeOutcome Executor::runAiExtract(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no AI service is selected on this node";
        return out;
    }

    // "priority: one of P1, P2" - the name is what the variable is called, the
    // rest is the hint the model gets.
    std::vector<std::pair<std::string, std::string>> fields;
    for (const auto& entry : parseList(node.param("fields"))) {
        std::string name = trim(entry), hint;
        size_t colon = name.find(':');
        if (colon != std::string::npos) {
            hint = trim(name.substr(colon + 1));
            name = trim(name.substr(0, colon));
        }
        if (!name.empty()) fields.push_back({name, hint});
    }
    if (fields.empty()) {
        out.ok = false;
        out.error = "no fields to extract - name at least one";
        return out;
    }

    std::string schema;
    for (const auto& [name, hint] : fields)
        schema += "  \"" + name + "\": " + (hint.empty() ? "..." : "// " + hint) + "\n";

    AiRequest req;
    req.system = expand(node.param(
        "system", "You read support tickets and return data. Answer with JSON only."));
    req.prompt = "Read the text below and return one JSON object with exactly these keys:\n{\n" +
                 schema +
                 "}\nUse an empty string for anything the text does not say. Return the JSON and "
                 "nothing else.\n\n---\n" +
                 expand(node.param("text"));
    req.modelOverride = node.param("model");
    req.timeoutMs = std::max(5, node.paramInt("timeout_seconds", 120)) * 1000;

    AiResponse res = AiService::complete(*conn, req);
    if (!res.ok) {
        out.ok = false;
        out.error = res.error;
        return out;
    }

    std::string document = firstJsonDocument(res.text);
    json parsed;
    if (!document.empty()) {
        try {
            parsed = json::parse(document);
        } catch (const std::exception&) {
            parsed = json();
        }
    }
    if (!parsed.is_object()) {
        out.ok = false;
        out.error = "the model did not answer with a JSON object";
        out.detail = "answer:\n" + truncate(res.text, 2000);
        return out;
    }

    std::string prefix = trim(node.param("prefix", "ticket"));
    std::vector<std::string> missing, found;
    for (const auto& [name, hint] : fields) {
        std::string key = prefix.empty() ? name : prefix + "." + name;
        if (!parsed.contains(name) || jsonValueToText(parsed[name]).empty()) {
            missing.push_back(name);
            setVar(key, "");
            continue;
        }
        setVar(key, jsonValueToText(parsed[name]));
        found.push_back(name + "=" + truncate(jsonValueToText(parsed[name]), 40));
    }
    if (!missing.empty() && node.paramBool("require_all", false)) {
        out.ok = false;
        out.error = "the text does not say: " + join(missing, ", ");
        out.detail = "answer:\n" + truncate(res.text, 2000);
        return out;
    }

    out.summary = countOf((int)fields.size() - (int)missing.size(), "field") + " read" +
                  (missing.empty() ? "" : ", " + countOf((int)missing.size(), "field") + " empty");
    out.detail = "answer:\n" + truncate(res.text, 2000) +
                 (found.empty() ? "" : "\n\n" + join(found, "\n"));
    return out;
}

Executor::NodeOutcome Executor::runAiAgent(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no agent CLI is selected on this node";
        return out;
    }
    if (!AiService::supportsAgentMode(*conn)) {
        out.ok = false;
        out.error = "'" + conn->name + "' cannot edit files - use the Claude CLI or the Copilot CLI";
        return out;
    }

    AiRequest req;
    req.prompt = expand(node.param("task"));
    req.modelOverride = node.param("model");
    req.agentMode = true;
    req.allowWrite = node.paramBool("allow_write", true);
    req.workingDir = expand(node.param("working_dir"));
    req.useWorktree = node.paramBool("use_worktree", true);
    req.worktreeLabel = truncate(expand(node.param("worktree_label")), 60);
    req.timeoutMs = std::max(10, node.paramInt("timeout_seconds", 900)) * 1000;

    bool remoteControl = node.paramBool("remote_control", false);

    if (dryRun_) {
        out.summary = remoteControl ? "dry run - no session was opened"
                                    : "dry run - the agent was not started";
        out.detail = "task:\n" + truncate(req.prompt, 2000);
        return out;
    }

    // A session someone takes over cannot be waited for: it is handed over and
    // the flow carries on, so there is no answer to store beyond the fact that
    // it started.
    if (remoteControl) {
        AiResponse opened;
        if (!AiService::startInteractive(*conn, req, opened)) {
            out.ok = false;
            out.error = opened.error;
            out.detail = "command: " + opened.commandLine;
            return out;
        }
        setVar(node.param("output_var", "ai.fix_result"), opened.text);
        if (!opened.worktreePath.empty()) setVar("ai.worktree", opened.worktreePath);
        out.summary = opened.text +
                      (opened.worktreePath.empty() ? "" : " (worktree: " + opened.worktreePath + ")");
        out.detail = "command: " + opened.commandLine + "\n\ntask:\n" + truncate(req.prompt, 1500);
        return out;
    }

    AiResponse res = AiService::complete(*conn, req);
    if (!res.ok) {
        out.ok = false;
        out.error = res.error;
        out.detail = "command: " + res.commandLine + "\n\ntask:\n" + truncate(req.prompt, 1500);
        return out;
    }
    setVar(node.param("output_var", "ai.fix_result"), res.text);
    if (!res.worktreePath.empty()) setVar("ai.worktree", res.worktreePath);
    out.summary = "agent finished in " + humanDuration(res.seconds) +
                  (res.worktreePath.empty() ? "" : " (worktree: " + res.worktreePath + ")");
    out.detail = "command: " + res.commandLine + "\n\ntask:\n" + truncate(req.prompt, 1500) +
                 "\n\nresult:\n" + truncate(res.text, 6000);
    return out;
}

// ------------------------------------------------------------------- actions
Executor::NodeOutcome Executor::runSendEmail(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no mailbox is selected on this node";
        return out;
    }
    std::string to = expand(node.param("to"));
    if (node.paramBool("reply_to_sender", true)) {
        auto it = vars_.find("email.from");
        if (it != vars_.end() && !trim(it->second).empty()) to = it->second;
    }
    EmailService::Outgoing message;
    message.to = to;
    message.cc = expand(node.param("cc"));
    message.bcc = expand(node.param("bcc"));
    message.subject = expand(node.param("subject"));
    message.body = expand(node.param("body"));
    message.html = node.paramBool("html", false);
    auto midIt = vars_.find("email.message_id");
    if (node.paramBool("reply_to_sender", true) && midIt != vars_.end())
        message.inReplyTo = midIt->second;

    if (trim(to).empty() && trim(message.cc).empty() && trim(message.bcc).empty()) {
        out.ok = false;
        out.error = "no recipient - the trigger had no sender and no address is configured";
        return out;
    }
    std::string copies;
    if (!trim(message.cc).empty()) copies += "\ncc: " + message.cc;
    if (!trim(message.bcc).empty()) copies += "\nbcc: " + message.bcc;
    out.detail = "to: " + to + copies + "\nsubject: " + message.subject + "\n\n" +
                 truncate(message.body, 3000);
    if (dryRun_) {
        out.summary = "dry run - would mail " + to;
        return out;
    }
    std::string error;
    if (!EmailService::send(*conn, message, error)) {
        out.ok = false;
        out.error = error;
        return out;
    }
    out.summary = "mailed " + (trim(to).empty() ? trim(message.cc) : to);
    return out;
}

Executor::NodeOutcome Executor::runSlack(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no Slack workspace is selected on this node";
        return out;
    }
    std::string channel = expand(node.param("channel"));
    std::string message = expand(node.param("message"));
    std::string threadTs = trim(expand(node.param("thread_ts")));
    std::string target = channel.empty() ? conn->param("default_channel", "?") : channel;
    if (!threadTs.empty()) target += " (in thread)";
    out.detail = "channel: " + target + "\n\n" + truncate(message, 3000);
    if (dryRun_) {
        out.summary = "dry run - would post to " + target;
        return out;
    }
    std::string error, postedTs, postedChannel;
    if (!SlackService::post(*conn, channel, message, threadTs, error, &postedTs, &postedChannel)) {
        out.ok = false;
        out.error = error;
        return out;
    }
    // The id of what was just posted is what lets a later node react to it or
    // rewrite it instead of adding a second message.
    std::string tsVar = trim(node.param("output_var", "slack.posted_ts"));
    if (!tsVar.empty() && !postedTs.empty()) setVar(tsVar, postedTs);
    if (!postedChannel.empty()) setVar("slack.posted_channel", postedChannel);
    out.summary = "posted to " + target;
    return out;
}

Executor::NodeOutcome Executor::runSlackReact(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no Slack workspace is selected on this node";
        return out;
    }
    std::string channel = expand(node.param("channel"));
    std::string ts = trim(expand(node.param("timestamp")));
    std::string emoji = trim(expand(node.param("emoji", "eyes")));
    out.detail = "channel: " + (channel.empty() ? conn->param("default_channel", "?") : channel) +
                 "\nmessage: " + ts + "\nemoji: :" + emoji + ":";
    if (ts.empty()) {
        out.ok = false;
        out.error = "no message id - this run did not start from a Slack message, so there is "
                    "nothing to react to";
        return out;
    }
    if (dryRun_) {
        out.summary = "dry run - would react with :" + emoji + ":";
        return out;
    }
    std::string error;
    if (!SlackService::react(*conn, channel, ts, emoji, error)) {
        out.ok = false;
        out.error = error;
        return out;
    }
    out.summary = "reacted with :" + emoji + ":";
    return out;
}

Executor::NodeOutcome Executor::runSlackUpdate(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no Slack workspace is selected on this node";
        return out;
    }
    std::string channel = expand(node.param("channel"));
    std::string ts = trim(expand(node.param("timestamp")));
    std::string message = expand(node.param("message"));
    out.detail = "message: " + ts + "\n\n" + truncate(message, 3000);
    if (ts.empty()) {
        out.ok = false;
        out.error = "no message id - point this at the id an earlier 'Send Slack message' stored";
        return out;
    }
    if (dryRun_) {
        out.summary = "dry run - would rewrite the message";
        return out;
    }
    std::string error;
    if (!SlackService::update(*conn, channel, ts, message, error)) {
        out.ok = false;
        out.error = error;
        return out;
    }
    out.summary = "rewrote the message";
    return out;
}

Executor::NodeOutcome Executor::runSql(const FlowNode& node) {
    NodeOutcome out;
    const Connection* conn = connectionFor(node);
    if (!conn) {
        out.ok = false;
        out.error = "no database is selected on this node";
        return out;
    }
    std::string statement = expand(node.param("query"));
    out.detail = statement;
    if (dryRun_) {
        out.summary = "dry run - the statement was not executed";
        return out;
    }
    SqlResult res = SqlService::query(*conn, statement);
    if (!res.ok) {
        out.ok = false;
        out.error = res.error;
        return out;
    }
    std::string summaryText =
        res.rows.empty() ? "statement executed" : (countOf((int)res.rows.size(), "row") + " returned");
    setVar(node.param("output_var", "sql.result"), res.raw);
    if (!res.rows.empty()) {
        for (const auto& [column, value] : res.rowMap(0)) setVar("sql." + column, value);
    }
    out.summary = summaryText + " in " + humanDuration(res.seconds);
    out.detail = statement + "\n\n" + truncate(res.raw, 3000);
    return out;
}

Executor::NodeOutcome Executor::runHttp(const FlowNode& node) {
    NodeOutcome out;
    HttpRequest req;
    req.method = node.param("method", "POST");
    req.url = expand(node.param("url"));
    req.body = expand(node.param("body"));
    req.timeoutMs = std::max(1, node.paramInt("timeout_seconds", 30)) * 1000;
    req.insecure = node.paramBool("insecure_tls", false);
    for (const auto& line : splitLines(expand(node.param("headers"))))
        if (!trim(line).empty()) req.headers.push_back(trim(line));
    if (trim(req.url).empty()) {
        out.ok = false;
        out.error = "the URL is empty";
        return out;
    }
    out.detail = req.method + " " + req.url + "\n\n" + truncate(req.body, 2000);
    if (dryRun_) {
        out.summary = "dry run - would call " + req.url;
        return out;
    }
    HttpResponse res = httpRequest(req);
    setVar(node.param("output_var", "http.response"), res.body);
    setVar("http.status", std::to_string(res.status));

    // An API that answers 204, or a webhook that answers 302, is not a failure if
    // the person who wired the node says so.
    std::vector<std::string> accepted = parseList(node.param("expect_status"));
    bool statusOk = res.ok();
    if (res.transportOk && !accepted.empty()) {
        statusOk = false;
        for (const auto& code : accepted)
            if (trim(code) == std::to_string(res.status)) statusOk = true;
    }
    if (!statusOk) {
        out.ok = false;
        out.error = accepted.empty()
                        ? res.failureReason()
                        : "HTTP " + std::to_string(res.status) + " is not one of " +
                              join(accepted, ", ");
        if (!res.transportOk) out.error = res.failureReason();
        out.detail += "\n\nresponse:\n" + truncate(res.body, 2000);
        return out;
    }
    out.summary = "HTTP " + std::to_string(res.status) + " in " + humanDuration(res.seconds);
    out.detail += "\n\nresponse:\n" + truncate(res.body, 3000);
    return out;
}

Executor::NodeOutcome Executor::runCommand(const FlowNode& node) {
    NodeOutcome out;
    std::string command = expand(node.param("command"));
    if (trim(command).empty()) {
        out.ok = false;
        out.error = "the command is empty";
        return out;
    }
    std::string workingDir = expand(node.param("working_dir"));
    out.detail = command + (workingDir.empty() ? "" : "\n(in " + workingDir + ")");
    if (dryRun_) {
        out.summary = "dry run - the command was not executed";
        return out;
    }
    ProcessResult res = runShell(command, {},
                                 std::max(1, node.paramInt("timeout_seconds", 120)) * 1000, workingDir);
    std::string combined = res.out + (trim(res.err).empty() ? "" : "\n" + res.err);
    setVar(node.param("output_var", "command.output"), trim(combined));
    setVar("command.exit_code", std::to_string(res.exitCode));
    if (!res.ok()) {
        out.ok = false;
        out.error = res.failureReason();
        out.detail += "\n\noutput:\n" + truncate(combined, 2000);
        return out;
    }
    out.summary = "command finished in " + humanDuration(res.seconds);
    out.detail += "\n\noutput:\n" + truncate(combined, 3000);
    return out;
}

Executor::NodeOutcome Executor::runWriteFile(const FlowNode& node) {
    NodeOutcome out;
    std::string path = trim(expand(node.param("path")));
    std::string content = expand(node.param("content"));
    bool append = node.param("mode", "append a line") != "overwrite the file";
    if (path.empty()) {
        out.ok = false;
        out.error = "no file to write to";
        return out;
    }
    out.detail = (append ? "append to " : "overwrite ") + path + "\n\n" + truncate(content, 2000);
    if (dryRun_) {
        out.summary = std::string("dry run - would ") + (append ? "append to " : "overwrite ") + path;
        return out;
    }
    bool ok = append ? appendFile(path, content + "\n") : writeFile(path, content);
    if (!ok) {
        out.ok = false;
        out.error = "could not write " + path + " - does the folder exist and is it writable?";
        return out;
    }
    out.summary = (append ? "appended to " : "wrote ") + path;
    return out;
}

Executor::NodeOutcome Executor::runRoute(const FlowNode& node) {
    NodeOutcome out;
    std::string value = expand(node.param("field"));
    std::string mode = node.param("match", "pattern (wildcards)");
    if (node.choices.empty()) {
        out.ok = false;
        out.error = "this router has no values to compare against";
        return out;
    }

    int index = -1;
    std::string matched;
    for (size_t i = 0; i < node.choices.size(); ++i) {
        std::string pattern = expand(node.choices[i]);
        if (trim(pattern).empty()) continue;
        bool hit = false;
        if (mode == "exactly") hit = equalsCI(trim(value), trim(pattern));
        else if (mode == "contains") hit = containsCI(value, pattern);
        else if (mode == "regex") {
            try {
                std::regex re(pattern, std::regex::icase | std::regex::ECMAScript);
                hit = std::regex_search(value, re);
            } catch (const std::regex_error& e) {
                out.ok = false;
                out.error = "'" + pattern + "' is not a valid regular expression: " + e.what();
                return out;
            }
        } else {
            hit = globMatch(pattern, value);
        }
        if (!hit) continue;
        index = (int)i;
        matched = pattern;
        break;
    }

    std::string varName = trim(node.param("output_var", "route.match"));
    if (index < 0) {
        // The else pin sits after the choices; leaving it unwired ends the branch
        // the way an unmatched filter does.
        out.pin = (int)node.choices.size();
        out.stopBranch = true;
        if (!varName.empty()) setVar(varName, "");
        out.summary = "'" + truncate(value, 60) + "' matched no branch";
        return out;
    }
    if (!varName.empty()) setVar(varName, matched);
    out.pin = index;
    out.summary = "'" + truncate(value, 40) + "' -> " + matched;
    return out;
}

Executor::NodeOutcome Executor::runDedupe(const FlowNode& node) {
    NodeOutcome out;
    std::string key = trim(expand(node.param("key")));
    if (key.empty()) {
        out.ok = false;
        out.error = "the key is empty - there is nothing to tell two events apart by";
        return out;
    }
    double window = std::max(0, node.paramInt("window_hours", 24)) * 3600.0;
    int maxKeys = std::max(10, node.paramInt("max_keys", 5000));
    std::string scope = flow_.id + "/" + std::to_string(node.id);

    std::string firstSeen;
    bool fresh = engine_.rememberKey(scope, key, window, maxKeys, firstSeen);
    setVar("dedupe.key", key);
    setVar("dedupe.first_seen", firstSeen);
    out.pin = fresh ? 0 : 1;
    out.stopBranch = !fresh;
    out.summary = fresh ? ("first time for '" + truncate(key, 60) + "'")
                        : ("already handled at " + firstSeen + ": '" + truncate(key, 50) + "'");
    return out;
}

Executor::NodeOutcome Executor::runParseJson(const FlowNode& node) {
    NodeOutcome out;
    std::string source = expand(node.param("source"));
    std::string document = firstJsonDocument(source);
    json parsed;
    try {
        parsed = json::parse(document.empty() ? source : document);
    } catch (const std::exception& e) {
        out.ok = false;
        out.error = std::string("this is not JSON: ") + e.what();
        out.detail = truncate(source, 2000);
        return out;
    }

    std::string prefix = trim(node.param("prefix", "json"));
    std::vector<std::string> paths = parseList(node.param("fields"));
    if (paths.empty()) {
        std::map<std::string, std::string> found;
        jsonToVariables(parsed, prefix, found);
        for (const auto& [name, value] : found) setVar(name, value);
        out.summary = countOf((int)found.size(), "value") + " read into {{" + prefix + ".*}}";
        out.detail = truncate(source, 2000);
        return out;
    }

    std::vector<std::string> missing;
    int read = 0;
    for (const auto& path : paths) {
        json value;
        std::string name = prefix.empty() ? path : prefix + "." + path;
        if (!jsonAtPath(parsed, path, value)) {
            missing.push_back(path);
            setVar(name, "");
            continue;
        }
        setVar(name, jsonValueToText(value));
        ++read;
    }
    if (!missing.empty() && node.paramBool("require_all", false)) {
        out.ok = false;
        out.error = "the JSON has no " + join(missing, ", ");
        out.detail = truncate(source, 2000);
        return out;
    }
    out.summary = countOf(read, "value") + " read" +
                  (missing.empty() ? "" : ", missing: " + join(missing, ", "));
    out.detail = truncate(source, 2000);
    return out;
}

// ------------------------------------------------------------------- control
Executor::NodeOutcome Executor::runControl(const FlowNode& node) {
    NodeOutcome out;
    if (node.type == "control.set_var") {
        std::string name = trim(node.param("name"));
        std::string value = expand(node.param("value"));
        if (name.empty()) {
            out.ok = false;
            out.error = "the variable has no name";
            return out;
        }
        setVar(name, value);
        out.summary = name + " = " + truncate(value, 120);
        return out;
    }
    if (node.type == "control.delay") {
        int seconds = std::max(0, node.paramInt("seconds", 30));
        interruptibleWait(seconds);
        out.summary = "waited " + humanDuration(seconds);
        return out;
    }
    if (node.type == "control.stop") {
        // Not a failure: the flow decided there is nothing to do, which must not
        // wake anybody up at night.
        std::string message = trim(expand(node.param("message")));
        if (status_ == RunStatus::Running) status_ = RunStatus::Filtered;
        out.followPin = false;
        out.stopBranch = true;
        out.summary = message.empty() ? "stopped here" : message;
        return out;
    }
    if (node.type == "control.fail") {
        out.ok = false;
        out.error = expand(node.param("message"));
        if (trim(out.error).empty()) out.error = "the flow raised an error";
        return out;
    }
    if (node.type == "action.resolve") {
        resolution_ = expand(node.param("note"));
        status_ = RunStatus::Resolved;
        out.summary = "closed: " + truncate(resolution_, 140);
        return out;
    }
    if (node.type == "action.note") {
        out.summary = truncate(expand(node.param("message")), 200);
        out.detail = expand(node.param("message"));
        return out;
    }
    out.ok = false;
    out.error = "unhandled control node '" + node.type + "'";
    return out;
}

} // namespace sb
