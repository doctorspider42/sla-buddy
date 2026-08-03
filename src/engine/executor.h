#pragma once
#include <map>
#include <string>

#include "engine/engine.h"
#include "model/model.h"

namespace sb {

// Walks a flow graph for one trigger event. Lives on a worker thread and
// reports every step back into the engine so the watch view can follow along
// while the run is still in progress.
class Executor {
public:
    Executor(Engine& engine, Config config, Project project, Flow flow, std::string runId,
             bool dryRun);

    // Returns the final status; `error` is filled when the run failed.
    RunStatus execute(int startNodeId, std::map<std::string, std::string> vars, std::string& error,
                      std::string& resolution);

    const std::map<std::string, std::string>& vars() const { return vars_; }

private:
    struct NodeOutcome {
        bool ok = true;
        int pin = 0;                  // output pin to follow
        bool followPin = true;
        std::string summary;
        std::string detail;
        std::string error;
        bool stopBranch = false;      // filter that did not match and has no wiring
    };

    void walk(int nodeId, int depth);
    NodeOutcome runNode(const FlowNode& node);

    NodeOutcome runFilter(const FlowNode& node);
    NodeOutcome runBusinessHours(const FlowNode& node);
    NodeOutcome runAiProcess(const FlowNode& node);
    NodeOutcome runAiChoice(const FlowNode& node);
    NodeOutcome runAiExtract(const FlowNode& node);
    NodeOutcome runAiAgent(const FlowNode& node);
    NodeOutcome runSendEmail(const FlowNode& node);
    NodeOutcome runSlack(const FlowNode& node);
    NodeOutcome runSlackReact(const FlowNode& node);
    NodeOutcome runSlackUpdate(const FlowNode& node);
    NodeOutcome runSql(const FlowNode& node);
    NodeOutcome runHttp(const FlowNode& node);
    NodeOutcome runCommand(const FlowNode& node);
    NodeOutcome runWriteFile(const FlowNode& node);
    NodeOutcome runRoute(const FlowNode& node);
    NodeOutcome runDedupe(const FlowNode& node);
    NodeOutcome runParseJson(const FlowNode& node);
    NodeOutcome runControl(const FlowNode& node);

    // Sleeps in short slices so stopping the watch loop is noticed at once.
    // False means the wait was cut short by a stop request.
    bool interruptibleWait(double seconds);

    std::string expand(const std::string& text) const;
    void setVar(const std::string& name, const std::string& value);
    const Connection* connectionFor(const FlowNode& node, ServiceKind* kindOut = nullptr) const;

    Engine& engine_;
    Config config_;
    Project project_;
    Flow flow_;
    std::string runId_;
    bool dryRun_ = false;

    std::map<std::string, std::string> vars_;
    RunStatus status_ = RunStatus::Running;   // resolved to Success at the end
    std::string error_;
    std::string resolution_;
    int stepBudget_ = 200;    // guards against loops in the graph
};

} // namespace sb
