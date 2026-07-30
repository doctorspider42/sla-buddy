#pragma once
#include <string>
#include <vector>

#include "model/model.h"

namespace sb {

struct AiRequest {
    std::string system;
    std::string prompt;
    std::string modelOverride;
    int timeoutMs = 120000;

    // Agent mode: the CLI is allowed to work on files in a directory.
    bool agentMode = false;
    std::string workingDir;
    bool allowWrite = true;
    bool useWorktree = false;      // isolate the changes in a git worktree
    std::string worktreeLabel;     // becomes part of the branch/directory name
};

struct AiResponse {
    bool ok = false;
    std::string text;
    std::string error;
    std::string model;
    std::string commandLine;       // what was actually run / called, for the timeline
    std::string worktreePath;      // set when a worktree was created
    double seconds = 0.0;
};

struct AiDecision {
    bool ok = false;
    int index = -1;                // index into the choices vector
    std::string choice;
    std::string reason;
    std::string rawAnswer;
    std::string error;
    std::string commandLine;
    double seconds = 0.0;
};

// One façade over the three AI back ends: the OpenAI HTTP API, the Claude CLI
// and the Copilot CLI. Prompt nodes use complete(), decision nodes use decide()
// and the "fix it" node uses complete() with agentMode.
class AiService {
public:
    static AiResponse complete(const Connection& conn, const AiRequest& req);

    // Asks the model to pick exactly one of `choices` and explain why.
    static AiDecision decide(const Connection& conn, const AiRequest& req,
                             const std::vector<std::string>& choices);

    // Opens an agent session in a window of its own and returns as soon as it is
    // running: nothing is captured, because the point is that a person - here or
    // through the CLI's own remote control - drives it. False leaves the reason
    // in res.error.
    static bool startInteractive(const Connection& conn, const AiRequest& req, AiResponse& res);

    static bool test(const Connection& conn, std::string& message);

    // True when this connection can act as an agent that edits files.
    static bool supportsAgentMode(const Connection& conn);
    // True when the CLI can create the git worktree itself (claude -w).
    static bool supportsNativeWorktree(const Connection& conn);
};

} // namespace sb
