#pragma once
#include <string>
#include <vector>

namespace sb {

struct ProcessResult {
    bool started = false;      // false when the executable could not be launched
    bool timedOut = false;
    int exitCode = -1;
    std::string out;
    std::string err;
    double seconds = 0.0;

    bool ok() const { return started && !timedOut && exitCode == 0; }
    // Best-effort single-line reason, for error banners.
    std::string failureReason() const;
};

// Runs an executable with an explicit argument vector (no shell involved, so
// arguments with spaces or quotes are safe) and captures stdout/stderr.
// `input` is written to the child's stdin, then stdin is closed.
ProcessResult runProcess(const std::string& exe,
                         const std::vector<std::string>& args,
                         const std::string& input = {},
                         int timeoutMs = 60000,
                         const std::string& workingDir = {});

// Runs a command line through the platform shell. Used for user-provided
// commands (custom AI CLI invocations, SQL clients) where pipes and shell
// syntax are expected.
ProcessResult runShell(const std::string& commandLine,
                       const std::string& input = {},
                       int timeoutMs = 60000,
                       const std::string& workingDir = {});

// Starts a program in a console window of its own and returns as soon as it is
// running. Nothing is captured and nothing is waited for: this is for a session
// the user drives by hand, not for a command whose answer a flow needs.
bool startDetached(const std::string& exe, const std::vector<std::string>& args,
                   const std::string& workingDir, std::string& error);

// Same lifetime semantics as startDetached, but without opening a terminal.
// Used for the tiny updater helper that waits for the current process to exit.
bool startDetachedHidden(const std::string& exe, const std::vector<std::string>& args,
                         const std::string& workingDir, std::string& error);

// True if the executable can be found on PATH.
bool executableExists(const std::string& exe);

std::string describeCommand(const std::string& exe, const std::vector<std::string>& args);

} // namespace sb
