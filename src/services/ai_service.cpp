#include "services/ai_service.h"

#include <algorithm>
#include <cctype>

#include <json.hpp>

#include "core/http.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/process.h"
#include "core/strutil.h"

using nlohmann::json;

namespace sb {
namespace {

constexpr const char* kSrc = "ai";

std::string modelFor(const Connection& conn, const AiRequest& req) {
    if (!trim(req.modelOverride).empty()) return trim(req.modelOverride);
    return trim(conn.param("model"));
}

// ------------------------------------------------------------- OpenAI backend
AiResponse completeOpenAi(const Connection& conn, const AiRequest& req) {
    AiResponse res;
    std::string key = resolveSecret(conn.param("api_key"));
    if (trim(key).empty()) {
        res.error = "the OpenAI connection has no API key (set it directly or as env:OPENAI_API_KEY)";
        return res;
    }
    std::string model = modelFor(conn, req);
    if (model.empty()) model = "gpt-4o-mini";
    res.model = model;

    json body;
    body["model"] = model;
    json messages = json::array();
    if (!trim(req.system).empty())
        messages.push_back({{"role", "system"}, {"content", req.system}});
    messages.push_back({{"role", "user"}, {"content", req.prompt}});
    body["messages"] = messages;
    std::string temp = trim(conn.param("temperature"));
    if (!temp.empty()) {
        try {
            body["temperature"] = std::stod(temp);
        } catch (...) {
        }
    }
    int maxTokens = conn.paramInt("max_tokens", 0);
    if (maxTokens > 0) body["max_completion_tokens"] = maxTokens;

    HttpRequest http;
    http.method = "POST";
    http.url = conn.param("base_url", "https://api.openai.com/v1") + "/chat/completions";
    http.headers = {"Authorization: Bearer " + key, "Content-Type: application/json"};
    http.body = body.dump();
    http.timeoutMs = req.timeoutMs;
    res.commandLine = "POST " + http.url + " (model " + model + ")";

    HttpResponse reply = httpRequest(http);
    res.seconds = reply.seconds;
    if (!reply.ok()) {
        res.error = reply.failureReason();
        // The API puts a readable explanation in error.message.
        try {
            json err = json::parse(reply.body);
            if (err.contains("error") && err["error"].contains("message"))
                res.error = "OpenAI: " + err["error"]["message"].get<std::string>();
        } catch (...) {
        }
        return res;
    }
    try {
        json parsed = json::parse(reply.body);
        if (parsed.contains("choices") && parsed["choices"].is_array() && !parsed["choices"].empty()) {
            res.text = trim(parsed["choices"][0]["message"].value("content", std::string()));
        }
        if (parsed.contains("model")) res.model = parsed.value("model", model);
    } catch (const std::exception& e) {
        res.error = std::string("could not read the OpenAI reply: ") + e.what();
        return res;
    }
    if (res.text.empty()) {
        res.error = "the model returned an empty answer";
        return res;
    }
    res.ok = true;
    return res;
}

// ---------------------------------------------------------------- CLI backend
struct Worktree {
    bool created = false;
    std::string path;
    std::string branch;
    std::string error;
};

// Creates an isolated git worktree so an agent's edits never touch the checkout
// the user is working in. Used for CLIs without their own worktree flag.
Worktree createWorktree(const std::string& repoDir, const std::string& label) {
    Worktree wt;
    std::string safeLabel;
    for (char c : label.empty() ? std::string("fix") : label)
        safeLabel.push_back(isalnum((unsigned char)c) ? (char)tolower(c) : '-');
    if (safeLabel.size() > 40) safeLabel.resize(40);
    wt.branch = "sla-buddy/" + safeLabel + "-" + newId("");
    wt.path = configDir() + "/worktrees/" + replaceAll(wt.branch, "/", "_");
    ensureDir(configDir() + "/worktrees");

    ProcessResult r = runProcess("git", {"-C", repoDir, "worktree", "add", "-b", wt.branch, wt.path},
                                 {}, 120000);
    if (!r.ok()) {
        wt.error = "could not create a git worktree in " + repoDir + ": " + r.failureReason();
        return wt;
    }
    wt.created = true;
    return wt;
}

AiResponse completeCli(const Connection& conn, const AiRequest& req) {
    AiResponse res;
    std::string exe = trim(conn.param("command", conn.kind == ServiceKind::ClaudeCli ? "claude" : "copilot"));
    if (exe.empty()) {
        res.error = "the connection has no CLI command configured";
        return res;
    }
    res.model = modelFor(conn, req);

    std::vector<std::string> args;
    for (const auto& a : split(trim(conn.param("prompt_args", "-p")), ' '))
        if (!trim(a).empty()) args.push_back(trim(a));

    std::string workingDir = trim(req.workingDir);
    bool ownWorktree = false;
    if (req.agentMode) {
        if (req.allowWrite) {
            for (const auto& a : split(trim(conn.param("agent_args")), ' '))
                if (!trim(a).empty()) args.push_back(trim(a));
        }
        if (req.useWorktree) {
            if (AiService::supportsNativeWorktree(conn)) {
                // The Claude CLI creates and manages the worktree itself.
                for (const auto& a : split(trim(conn.param("worktree_args", "-w")), ' '))
                    if (!trim(a).empty()) args.push_back(trim(a));
                res.worktreePath = "(created by " + exe + ")";
            } else if (!workingDir.empty()) {
                Worktree wt = createWorktree(workingDir, req.worktreeLabel);
                if (!wt.created) {
                    res.error = wt.error;
                    return res;
                }
                workingDir = wt.path;
                res.worktreePath = wt.path;
                ownWorktree = true;
                SB_LOG_INFO(kSrc, "agent runs in worktree " + wt.path + " (branch " + wt.branch + ")");
            } else {
                res.error = "a worktree was requested but the node has no working directory";
                return res;
            }
        }
    }

    if (!res.model.empty()) {
        args.push_back("--model");
        args.push_back(res.model);
    }

    std::string prompt = req.prompt;
    if (!trim(req.system).empty()) prompt = trim(req.system) + "\n\n" + prompt;

    // Multi-line prompts survive stdin unharmed. Passing them as an argument
    // works too, but a .cmd shim (npm installs one on Windows) goes through
    // cmd.exe, which cannot carry line breaks.
    const char* defaultInput = conn.kind == ServiceKind::ClaudeCli ? "stdin" : "argument";
    bool viaStdin = toLower(trim(conn.param("prompt_input", defaultInput))) == "stdin";
    std::string stdinText;
    if (viaStdin) stdinText = prompt;
    else args.push_back(prompt);

    res.commandLine = describeCommand(exe, args) + (viaStdin ? "  [prompt on stdin]" : "");
    if (ownWorktree) res.commandLine += "  [cwd " + workingDir + "]";

    ProcessResult proc = runProcess(exe, args, stdinText, req.timeoutMs, workingDir);
    res.seconds = proc.seconds;
    if (!proc.started) {
        res.error = "could not run '" + exe + "' - is the CLI installed and on PATH?";
        return res;
    }
    if (proc.timedOut) {
        res.error = "the CLI did not finish within " + humanDuration(proc.seconds);
        return res;
    }
    if (proc.exitCode != 0) {
        res.error = "the CLI failed: " + truncate(trim(proc.err.empty() ? proc.out : proc.err), 500);
        return res;
    }
    res.text = trim(proc.out);
    if (res.text.empty()) res.text = trim(proc.err);
    if (res.text.empty()) {
        res.error = "the CLI produced no output";
        return res;
    }
    res.ok = true;
    return res;
}

// Pulls a choice out of a free-form answer: exact match first, then a JSON
// object, then a substring match. Models are not always obedient.
int matchChoice(const std::string& answer, const std::vector<std::string>& choices,
                std::string& reason) {
    std::string trimmed = trim(answer);

    // 1. A JSON object with "choice" / "reason".
    size_t brace = trimmed.find('{');
    if (brace != std::string::npos) {
        size_t endBrace = trimmed.rfind('}');
        if (endBrace != std::string::npos && endBrace > brace) {
            try {
                json j = json::parse(trimmed.substr(brace, endBrace - brace + 1));
                std::string picked = trim(j.value("choice", j.value("decision", std::string())));
                if (j.contains("reason")) reason = trim(j.value("reason", std::string()));
                if (!picked.empty()) {
                    for (size_t i = 0; i < choices.size(); ++i)
                        if (equalsCI(trim(choices[i]), picked)) return (int)i;
                    for (size_t i = 0; i < choices.size(); ++i)
                        if (containsCI(picked, trim(choices[i]))) return (int)i;
                }
            } catch (...) {
            }
        }
    }

    // 2. The whole answer is one of the choices.
    for (size_t i = 0; i < choices.size(); ++i)
        if (equalsCI(trimmed, trim(choices[i]))) return (int)i;

    // 3. The first line is one of the choices.
    std::vector<std::string> lines = splitLines(trimmed);
    if (!lines.empty()) {
        std::string first = trim(lines.front());
        for (size_t i = 0; i < choices.size(); ++i)
            if (equalsCI(first, trim(choices[i]))) return (int)i;
    }

    // 4. Earliest mention of a choice anywhere in the answer.
    int best = -1;
    size_t bestPos = std::string::npos;
    std::string lowered = toLower(trimmed);
    for (size_t i = 0; i < choices.size(); ++i) {
        std::string c = toLower(trim(choices[i]));
        if (c.empty()) continue;
        size_t pos = lowered.find(c);
        if (pos != std::string::npos && pos < bestPos) {
            bestPos = pos;
            best = (int)i;
        }
    }
    if (reason.empty() && best >= 0) reason = truncate(trimmed, 400);
    return best;
}

} // namespace

bool AiService::supportsAgentMode(const Connection& conn) {
    return conn.kind == ServiceKind::ClaudeCli || conn.kind == ServiceKind::CopilotCli;
}

bool AiService::supportsNativeWorktree(const Connection& conn) {
    // `claude -w` runs the session in a fresh worktree; Copilot has no equivalent.
    return conn.kind == ServiceKind::ClaudeCli && !trim(conn.param("worktree_args", "-w")).empty();
}

AiResponse AiService::complete(const Connection& conn, const AiRequest& req) {
    AiResponse res;
    if (!isAiService(conn.kind)) {
        res.error = "connection '" + conn.name + "' is not an AI service";
        return res;
    }
    if (req.agentMode && conn.kind == ServiceKind::OpenAi) {
        res.error = "the OpenAI API cannot edit files - point the 'AI: fix it' node at the "
                    "Claude CLI or the Copilot CLI";
        return res;
    }
    if (conn.kind == ServiceKind::OpenAi) return completeOpenAi(conn, req);
    return completeCli(conn, req);
}

bool AiService::startInteractive(const Connection& conn, const AiRequest& req, AiResponse& res) {
    if (!supportsAgentMode(conn)) {
        res.error = "'" + conn.name +
                    "' is not a command line agent - a session can only be opened for the "
                    "Claude CLI or the Copilot CLI";
        return false;
    }
    std::string exe = trim(conn.param("command", conn.kind == ServiceKind::ClaudeCli ? "claude" : "copilot"));
    if (exe.empty()) {
        res.error = "the connection has no CLI command configured";
        return false;
    }
    res.model = modelFor(conn, req);

    // No prompt_args here: -p is exactly what turns the session into a one-shot
    // answer, which is the opposite of what this is for.
    std::vector<std::string> args;
    for (const auto& a : split(trim(conn.param("remote_args")), ' '))
        if (!trim(a).empty()) args.push_back(trim(a));
    if (req.allowWrite)
        for (const auto& a : split(trim(conn.param("agent_args")), ' '))
            if (!trim(a).empty()) args.push_back(trim(a));

    std::string workingDir = trim(req.workingDir);
    if (req.useWorktree) {
        if (supportsNativeWorktree(conn)) {
            for (const auto& a : split(trim(conn.param("worktree_args", "-w")), ' '))
                if (!trim(a).empty()) args.push_back(trim(a));
            res.worktreePath = "(created by " + exe + ")";
        } else if (!workingDir.empty()) {
            Worktree wt = createWorktree(workingDir, req.worktreeLabel);
            if (!wt.created) {
                res.error = wt.error;
                return false;
            }
            workingDir = wt.path;
            res.worktreePath = wt.path;
        } else {
            res.error = "a worktree was requested but the node has no working directory";
            return false;
        }
    }
    if (!res.model.empty()) {
        args.push_back("--model");
        args.push_back(res.model);
    }

    // The task is the first thing typed into the session, so the person taking
    // it over does not have to describe the ticket again.
    std::string prompt = req.prompt;
    if (!trim(req.system).empty()) prompt = trim(req.system) + "\n\n" + prompt;
    if (!trim(prompt).empty()) args.push_back(prompt);

    res.commandLine = describeCommand(exe, args);
    if (!workingDir.empty()) res.commandLine += "  [cwd " + workingDir + "]";

    std::string error;
    if (!startDetached(exe, args, workingDir, error)) {
        res.error = error;
        return false;
    }
    SB_LOG_INFO(kSrc, "agent session opened: " + res.commandLine);
    res.ok = true;
    res.text = trim(conn.param("remote_args")).empty()
                   ? "session started in a window on this machine"
                   : "session started - it can be taken over remotely";
    return true;
}

AiDecision AiService::decide(const Connection& conn, const AiRequest& req,
                             const std::vector<std::string>& choices) {
    AiDecision decision;
    std::vector<std::string> clean;
    for (const auto& c : choices)
        if (!trim(c).empty()) clean.push_back(trim(c));
    if (clean.empty()) {
        decision.error = "the decision node has no choices defined";
        return decision;
    }

    AiRequest ask = req;
    std::string options;
    for (size_t i = 0; i < clean.size(); ++i) options += "  " + std::to_string(i + 1) + ". " + clean[i] + "\n";
    ask.prompt = req.prompt + "\n\nAvailable options:\n" + options +
                 "\nAnswer with a single JSON object and nothing else:\n"
                 "{\"choice\": \"<exactly one option from the list>\", \"reason\": \"<one short sentence>\"}";
    if (trim(ask.system).empty())
        ask.system = "You classify support tickets. Answer with JSON only.";

    AiResponse res = complete(conn, ask);
    decision.seconds = res.seconds;
    decision.commandLine = res.commandLine;
    decision.rawAnswer = res.text;
    if (!res.ok) {
        decision.error = res.error;
        return decision;
    }

    std::string reason;
    int index = matchChoice(res.text, clean, reason);
    if (index < 0) {
        decision.error = "the model answered '" + truncate(res.text, 200) +
                         "', which matches none of the defined choices";
        return decision;
    }
    decision.ok = true;
    decision.index = index;
    decision.choice = clean[index];
    decision.reason = reason.empty() ? truncate(res.text, 300) : reason;
    return decision;
}

bool AiService::test(const Connection& conn, std::string& message) {
    AiRequest req;
    req.system = "You are a connectivity probe.";
    req.prompt = "Reply with exactly: SLA Buddy online";
    req.timeoutMs = std::max(20, conn.paramInt("timeout_seconds", 60)) * 1000;

    AiResponse res = complete(conn, req);
    if (!res.ok) {
        message = res.error;
        return false;
    }
    message = "answered in " + humanDuration(res.seconds) +
              (res.model.empty() ? "" : " (model " + res.model + ")") + ": " + truncate(res.text, 120);
    return true;
}

} // namespace sb
