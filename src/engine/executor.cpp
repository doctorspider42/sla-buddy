#include "engine/executor.h"

#include <algorithm>
#include <chrono>
#include <regex>
#include <thread>

#include "core/http.h"
#include "core/log.h"
#include "core/process.h"
#include "core/strutil.h"
#include "model/nodespec.h"
#include "services/ai_service.h"
#include "services/email_service.h"
#include "services/slack_service.h"
#include "services/sql_service.h"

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

    double started = monoNow();
    NodeOutcome outcome;
    try {
        outcome = runNode(*node);
    } catch (const std::exception& e) {
        outcome.ok = false;
        outcome.error = std::string("internal error: ") + e.what();
    }
    double elapsed = monoNow() - started;

    std::vector<std::string> outputs = nodeOutputs(*node);
    const NodeSpec* spec = findNodeSpec(node->type);
    int errorPin = (spec && spec->canFail) ? (int)outputs.size() - 1 : -1;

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

// ------------------------------------------------------------------ dispatch
Executor::NodeOutcome Executor::runNode(const FlowNode& node) {
    if (node.type == "filter.sender" || node.type == "filter.subject" || node.type == "filter.field")
        return runFilter(node);
    if (node.type == "ai.process") return runAiProcess(node);
    if (node.type == "ai.choice") return runAiChoice(node);
    if (node.type == "ai.agent") return runAiAgent(node);
    if (node.type == "action.send_email") return runSendEmail(node);
    if (node.type == "action.slack") return runSlack(node);
    if (node.type == "action.sql") return runSql(node);
    if (node.type == "action.http") return runHttp(node);
    if (node.type == "action.command") return runCommand(node);
    if (node.type == "action.resolve" || node.type == "action.note" ||
        node.type == "control.set_var" || node.type == "control.delay" || node.type == "control.fail")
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
        if (op == "contains") matched = containsCI(left, right);
        else if (op == "not contains") matched = !containsCI(left, right);
        else if (op == "equals") matched = equalsCI(trim(left), trim(right));
        else if (op == "not equals") matched = !equalsCI(trim(left), trim(right));
        else if (op == "glob") matched = globMatch(right, left);
        else if (op == "is empty") matched = trim(left).empty();
        else if (op == "is not empty") matched = !trim(left).empty();
        else if (op == "regex") {
            try {
                std::regex re(right, std::regex::icase | std::regex::ECMAScript);
                matched = std::regex_search(left, re);
            } catch (const std::regex_error& e) {
                out.ok = false;
                out.error = std::string("the regular expression is invalid: ") + e.what();
                return out;
            }
        } else if (op == "number >" || op == "number <") {
            bool lok = false, rok = false;
            double lv = numberOf(left, lok), rv = numberOf(right, rok);
            if (!lok || !rok) {
                out.ok = false;
                out.error = "'" + truncate(left, 40) + "' and '" + truncate(right, 40) +
                            "' are not both numbers";
                return out;
            }
            matched = (op == "number >") ? lv > rv : lv < rv;
        }
        how = op + " '" + truncate(right, 60) + "'";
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
    std::string subject = expand(node.param("subject"));
    std::string body = expand(node.param("body"));
    std::string inReplyTo;
    auto midIt = vars_.find("email.message_id");
    if (node.paramBool("reply_to_sender", true) && midIt != vars_.end()) inReplyTo = midIt->second;

    if (trim(to).empty()) {
        out.ok = false;
        out.error = "no recipient - the trigger had no sender and no address is configured";
        return out;
    }
    out.detail = "to: " + to + "\nsubject: " + subject + "\n\n" + truncate(body, 3000);
    if (dryRun_) {
        out.summary = "dry run - would mail " + to;
        return out;
    }
    std::string error;
    if (!EmailService::send(*conn, to, subject, body, inReplyTo, error)) {
        out.ok = false;
        out.error = error;
        return out;
    }
    out.summary = "mailed " + to;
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
    std::string error;
    if (!SlackService::post(*conn, channel, message, threadTs, error)) {
        out.ok = false;
        out.error = error;
        return out;
    }
    out.summary = "posted to " + target;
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
    if (!res.ok()) {
        out.ok = false;
        out.error = res.failureReason();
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
        for (int i = 0; i < seconds * 10 && !engine_.stopping(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        out.summary = "waited " + humanDuration(seconds);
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
