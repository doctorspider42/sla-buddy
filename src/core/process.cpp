#include "core/process.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>

#include "core/log.h"
#include "core/strutil.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace sb {

std::string ProcessResult::failureReason() const {
    if (!started) return "could not start the process (is it installed and on PATH?)";
    if (timedOut) return "timed out after " + humanDuration(seconds);
    if (exitCode != 0) {
        std::string detail = trim(err.empty() ? out : err);
        if (detail.empty()) return "exit code " + std::to_string(exitCode);
        return "exit code " + std::to_string(exitCode) + ": " + truncate(detail, 400);
    }
    return {};
}

std::string describeCommand(const std::string& exe, const std::vector<std::string>& args) {
    std::string s = shellQuote(exe);
    for (const auto& a : args) s += " " + shellQuote(a);
    return s;
}

#if defined(_WIN32)

static std::string quoteWinArg(const std::string& arg) {
    if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string::npos) return arg;
    std::string out = "\"";
    for (size_t i = 0;; ++i) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == '\\') {
            ++i;
            ++backslashes;
        }
        if (i == arg.size()) {
            out.append(backslashes * 2, '\\');
            break;
        }
        if (arg[i] == '"') {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
        } else {
            out.append(backslashes, '\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back('"');
    return out;
}

bool fileIsPresent(const std::string& path) {
    DWORD attributes = GetFileAttributesA(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool endsWithCI(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    return equalsCI(s.substr(s.size() - suffix.size()), suffix);
}

// CreateProcess does not apply PATH/PATHEXT the way a shell does, so a bare
// "claude" or "copilot" would never be found: npm and winget install those as
// .cmd or .ps1 shims. Resolve the real file here.
std::string resolveWindowsExecutable(const std::string& exe) {
    if (exe.empty()) return exe;
    bool hasSeparator = exe.find('\\') != std::string::npos || exe.find('/') != std::string::npos;
    if (hasSeparator) return fileIsPresent(exe) ? exe : exe;

    std::vector<std::string> extensions;
    if (exe.find('.') != std::string::npos) {
        extensions.push_back("");   // the caller already named the extension
    } else {
        // Prefer real executables, then batch shims, then a PowerShell shim.
        extensions = {".exe", ".com", ".cmd", ".bat", ".ps1"};
    }

    std::vector<std::string> dirs;
    const char* pathEnv = std::getenv("PATH");
    if (pathEnv) {
        std::string current;
        for (const char* p = pathEnv;; ++p) {
            if (*p == ';' || *p == '\0') {
                if (!current.empty()) dirs.push_back(current);
                current.clear();
                if (*p == '\0') break;
            } else {
                current.push_back(*p);
            }
        }
    }
    dirs.insert(dirs.begin(), ".");

    for (const auto& ext : extensions) {
        for (const auto& dir : dirs) {
            std::string candidate = dir;
            if (!candidate.empty() && candidate.back() != '\\' && candidate.back() != '/')
                candidate += "\\";
            candidate += exe + ext;
            if (fileIsPresent(candidate)) return candidate;
        }
    }
    return exe;   // let CreateProcess fail with a real error
}

// cmd.exe stops parsing its command line at the first newline, so an argument
// containing one would be silently cut in half. Collapsing the newlines keeps
// the whole text; callers that need exact formatting should use stdin instead.
std::string flattenNewlines(const std::string& s, bool& changed) {
    std::string out = s;
    for (char& c : out) {
        if (c == '\r' || c == '\n') {
            c = ' ';
            changed = true;
        }
    }
    return out;
}

// The command line CreateProcess is given. A .cmd shim needs cmd.exe and a .ps1
// needs powershell; an interactive session must not be told to be
// non-interactive, which is the only difference between the two callers.
static std::string windowsCommandLine(const std::string& resolved,
                                      const std::vector<std::string>& args, bool interactive) {
    if (endsWithCI(resolved, ".cmd") || endsWithCI(resolved, ".bat")) {
        bool flattened = false;
        std::string cmd = "cmd.exe /d /s /c \"" + quoteWinArg(resolved);
        for (const auto& a : args) cmd += " " + quoteWinArg(flattenNewlines(a, flattened));
        cmd += "\"";
        if (flattened)
            SB_LOG_DEBUG("process", "line breaks in the arguments of " + resolved +
                                        " were replaced with spaces (cmd.exe limitation)");
        return cmd;
    }
    if (endsWithCI(resolved, ".ps1")) {
        std::string cmd = "powershell.exe -NoProfile -ExecutionPolicy Bypass";
        if (!interactive) cmd += " -NonInteractive";
        cmd += " -File " + quoteWinArg(resolved);
        for (const auto& a : args) cmd += " " + quoteWinArg(a);
        return cmd;
    }
    std::string cmd = quoteWinArg(resolved);
    for (const auto& a : args) cmd += " " + quoteWinArg(a);
    return cmd;
}

struct Pipe {
    HANDLE read = nullptr;
    HANDLE write = nullptr;
    ~Pipe() {
        if (read) CloseHandle(read);
        if (write) CloseHandle(write);
    }
    bool create(bool inheritRead) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        if (!CreatePipe(&read, &write, &sa, 0)) return false;
        SetHandleInformation(inheritRead ? write : read, HANDLE_FLAG_INHERIT, 0);
        return true;
    }
};

static bool drainPipe(HANDLE h, std::string& into) {
    bool any = false;
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &available, nullptr)) return any;
        if (available == 0) return any;
        char buf[8192];
        DWORD toRead = available > sizeof(buf) ? (DWORD)sizeof(buf) : available;
        DWORD got = 0;
        if (!ReadFile(h, buf, toRead, &got, nullptr) || got == 0) return any;
        into.append(buf, got);
        any = true;
    }
}

static ProcessResult runWin(const std::string& commandLine, const std::string& input, int timeoutMs,
                            const std::string& workingDir) {
    ProcessResult res;
    auto start = std::chrono::steady_clock::now();

    Pipe inPipe, outPipe, errPipe;
    if (!inPipe.create(true) || !outPipe.create(false) || !errPipe.create(false)) {
        res.err = "failed to create pipes";
        return res;
    }

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inPipe.read;
    si.hStdOutput = outPipe.write;
    si.hStdError = errPipe.write;

    PROCESS_INFORMATION pi{};
    std::string cmd = commandLine;   // CreateProcess may modify the buffer
    std::vector<char> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back('\0');

    BOOL ok = CreateProcessA(nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr,
                             workingDir.empty() ? nullptr : workingDir.c_str(), &si, &pi);
    if (!ok) {
        res.err = "CreateProcess failed (error " + std::to_string((int)GetLastError()) + ")";
        return res;
    }
    res.started = true;

    // The child owns the write ends now; close ours so reads see EOF.
    CloseHandle(outPipe.write);
    outPipe.write = nullptr;
    CloseHandle(errPipe.write);
    errPipe.write = nullptr;
    CloseHandle(inPipe.read);
    inPipe.read = nullptr;

    size_t inputPos = 0;
    bool stdinClosed = false;
    for (;;) {
        if (!stdinClosed) {
            if (inputPos < input.size()) {
                DWORD chunk = (DWORD)std::min<size_t>(4096, input.size() - inputPos);
                DWORD written = 0;
                if (!WriteFile(inPipe.write, input.data() + inputPos, chunk, &written, nullptr)) {
                    stdinClosed = true;
                } else {
                    inputPos += written;
                }
            }
            if (inputPos >= input.size()) {
                CloseHandle(inPipe.write);
                inPipe.write = nullptr;
                stdinClosed = true;
            }
        }

        drainPipe(outPipe.read, res.out);
        drainPipe(errPipe.read, res.err);

        DWORD wait = WaitForSingleObject(pi.hProcess, 10);
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (wait == WAIT_OBJECT_0) {
            drainPipe(outPipe.read, res.out);
            drainPipe(errPipe.read, res.err);
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            res.exitCode = (int)code;
            res.seconds = elapsed;
            break;
        }
        if (timeoutMs > 0 && elapsed * 1000.0 > timeoutMs) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            res.timedOut = true;
            res.seconds = elapsed;
            break;
        }
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return res;
}

#else // POSIX

static ProcessResult runPosix(const std::vector<std::string>& argv, const std::string& input,
                              int timeoutMs, const std::string& workingDir) {
    ProcessResult res;
    auto start = std::chrono::steady_clock::now();
    if (argv.empty()) {
        res.err = "empty command";
        return res;
    }

    int inPipe[2], outPipe[2], errPipe[2];
    if (pipe(inPipe) != 0) {
        res.err = "pipe() failed";
        return res;
    }
    if (pipe(outPipe) != 0) {
        close(inPipe[0]); close(inPipe[1]);
        res.err = "pipe() failed";
        return res;
    }
    if (pipe(errPipe) != 0) {
        close(inPipe[0]); close(inPipe[1]); close(outPipe[0]); close(outPipe[1]);
        res.err = "pipe() failed";
        return res;
    }

    pid_t pid = fork();
    if (pid < 0) {
        res.err = "fork() failed";
        return res;
    }
    if (pid == 0) {
        dup2(inPipe[0], STDIN_FILENO);
        dup2(outPipe[1], STDOUT_FILENO);
        dup2(errPipe[1], STDERR_FILENO);
        close(inPipe[0]); close(inPipe[1]);
        close(outPipe[0]); close(outPipe[1]);
        close(errPipe[0]); close(errPipe[1]);
        if (!workingDir.empty()) {
            if (chdir(workingDir.c_str()) != 0) _exit(127);
        }
        std::vector<char*> cargv;
        for (const auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
        cargv.push_back(nullptr);
        execvp(cargv[0], cargv.data());
        _exit(127);
    }

    close(inPipe[0]);
    close(outPipe[1]);
    close(errPipe[1]);
    fcntl(outPipe[0], F_SETFL, O_NONBLOCK);
    fcntl(errPipe[0], F_SETFL, O_NONBLOCK);
    fcntl(inPipe[1], F_SETFL, O_NONBLOCK);
    signal(SIGPIPE, SIG_IGN);
    res.started = true;

    size_t inputPos = 0;
    bool stdinOpen = true;
    bool outOpen = true, errOpen = true;
    for (;;) {
        struct pollfd fds[3];
        int n = 0;
        int outIdx = -1, errIdx = -1, inIdx = -1;
        if (outOpen) { fds[n] = {outPipe[0], POLLIN, 0}; outIdx = n++; }
        if (errOpen) { fds[n] = {errPipe[0], POLLIN, 0}; errIdx = n++; }
        if (stdinOpen) { fds[n] = {inPipe[1], POLLOUT, 0}; inIdx = n++; }

        if (n > 0) poll(fds, n, 20);

        char buf[8192];
        if (outIdx >= 0 && (fds[outIdx].revents & (POLLIN | POLLHUP))) {
            ssize_t got;
            while ((got = read(outPipe[0], buf, sizeof(buf))) > 0) res.out.append(buf, (size_t)got);
            if (got == 0) { outOpen = false; close(outPipe[0]); }
        }
        if (errIdx >= 0 && (fds[errIdx].revents & (POLLIN | POLLHUP))) {
            ssize_t got;
            while ((got = read(errPipe[0], buf, sizeof(buf))) > 0) res.err.append(buf, (size_t)got);
            if (got == 0) { errOpen = false; close(errPipe[0]); }
        }
        if (inIdx >= 0 && (fds[inIdx].revents & (POLLOUT | POLLERR | POLLHUP))) {
            if (inputPos < input.size()) {
                ssize_t wrote = write(inPipe[1], input.data() + inputPos,
                                      std::min<size_t>(4096, input.size() - inputPos));
                if (wrote > 0) inputPos += (size_t)wrote;
                else if (wrote < 0 && errno != EAGAIN) inputPos = input.size();
            }
            if (inputPos >= input.size()) {
                close(inPipe[1]);
                stdinOpen = false;
            }
        }

        int status = 0;
        pid_t done = waitpid(pid, &status, WNOHANG);
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (done == pid) {
            // Drain whatever is still buffered in the pipes.
            char tail[8192];
            ssize_t got;
            if (outOpen) while ((got = read(outPipe[0], tail, sizeof(tail))) > 0) res.out.append(tail, (size_t)got);
            if (errOpen) while ((got = read(errPipe[0], tail, sizeof(tail))) > 0) res.err.append(tail, (size_t)got);
            res.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            res.seconds = elapsed;
            break;
        }
        if (timeoutMs > 0 && elapsed * 1000.0 > timeoutMs) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            res.timedOut = true;
            res.seconds = elapsed;
            break;
        }
    }

    if (outOpen) close(outPipe[0]);
    if (errOpen) close(errPipe[0]);
    if (stdinOpen) close(inPipe[1]);
    return res;
}

#endif

ProcessResult runProcess(const std::string& exe, const std::vector<std::string>& args,
                         const std::string& input, int timeoutMs, const std::string& workingDir) {
#if defined(_WIN32)
    // Batch files need an interpreter. With /s cmd strips the outer quotes,
    // which keeps paths containing spaces intact.
    std::string resolved = resolveWindowsExecutable(exe);
    return runWin(windowsCommandLine(resolved, args, false), input, timeoutMs, workingDir);
#else
    std::vector<std::string> argv;
    argv.push_back(exe);
    for (const auto& a : args) argv.push_back(a);
    return runPosix(argv, input, timeoutMs, workingDir);
#endif
}

ProcessResult runShell(const std::string& commandLine, const std::string& input, int timeoutMs,
                       const std::string& workingDir) {
#if defined(_WIN32)
    std::string cmd = "cmd.exe /d /s /c \"" + commandLine + "\"";
    return runWin(cmd, input, timeoutMs, workingDir);
#else
    return runPosix({"/bin/sh", "-c", commandLine}, input, timeoutMs, workingDir);
#endif
}

#if !defined(_WIN32)
// Double fork so the session outlives SLA Buddy and leaves no zombie behind.
static bool spawnDetached(const std::vector<std::string>& argv, const std::string& workingDir) {
    if (argv.empty()) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        setsid();
        if (fork() != 0) _exit(0);
        if (!workingDir.empty() && chdir(workingDir.c_str()) != 0) _exit(127);
        std::vector<char*> cargv;
        for (const auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
        cargv.push_back(nullptr);
        execvp(cargv[0], cargv.data());
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return true;
}
#endif

bool startDetached(const std::string& exe, const std::vector<std::string>& args,
                   const std::string& workingDir, std::string& error) {
    if (trim(exe).empty()) {
        error = "no command to start";
        return false;
    }
    if (!executableExists(exe)) {
        error = "'" + exe + "' was not found on PATH - set the full path in the connection";
        return false;
    }
#if defined(_WIN32)
    std::string resolved = resolveWindowsExecutable(exe);
    std::string cmd = windowsCommandLine(resolved, args, true);
    std::vector<char> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back('\0');

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // A console of its own: the session needs a terminal to talk to, and it has
    // to stay alive after SLA Buddy is closed.
    BOOL ok = CreateProcessA(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE,
                             CREATE_NEW_CONSOLE, nullptr,
                             workingDir.empty() ? nullptr : workingDir.c_str(), &si, &pi);
    if (!ok) {
        error = "could not start '" + exe + "' (error " + std::to_string((int)GetLastError()) + ")";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    // Preferably in a terminal window the user can see; failing that, straight
    // into whatever terminal SLA Buddy itself was started from.
    std::string command;
    if (!workingDir.empty()) command += "cd " + shellQuote(workingDir) + " && ";
    command += describeCommand(exe, args);
    for (const char* terminal : {"x-terminal-emulator", "gnome-terminal", "konsole",
                                 "xfce4-terminal", "xterm"}) {
        if (!executableExists(terminal)) continue;
        if (spawnDetached({terminal, "-e", "/bin/sh", "-c", command}, workingDir)) return true;
    }
    std::vector<std::string> argv;
    argv.push_back(exe);
    for (const auto& a : args) argv.push_back(a);
    if (spawnDetached(argv, workingDir)) return true;
    error = "could not start '" + exe + "'";
    return false;
#endif
}

bool startDetachedHidden(const std::string& exe, const std::vector<std::string>& args,
                         const std::string& workingDir, std::string& error) {
    if (trim(exe).empty()) {
        error = "no command to start";
        return false;
    }
    if (!executableExists(exe)) {
        error = "'" + exe + "' was not found on PATH";
        return false;
    }
#if defined(_WIN32)
    std::string resolved = resolveWindowsExecutable(exe);
    std::string cmd = windowsCommandLine(resolved, args, true);
    std::vector<char> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back('\0');
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // CREATE_NO_WINDOW keeps the helper invisible while still allowing it to
    // outlive the parent. Combining it with DETACHED_PROCESS can make Windows
    // PowerShell exit before it evaluates the updater script.
    BOOL ok = CreateProcessA(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE,
                             CREATE_NO_WINDOW, nullptr,
                             workingDir.empty() ? nullptr : workingDir.c_str(), &si, &pi);
    if (!ok) {
        error = "could not start update helper (error " +
                std::to_string((int)GetLastError()) + ")";
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    std::vector<std::string> argv;
    argv.push_back(exe);
    for (const auto& arg : args) argv.push_back(arg);
    if (spawnDetached(argv, workingDir)) return true;
    error = "could not start '" + exe + "'";
    return false;
#endif
}

bool executableExists(const std::string& exe) {
    if (exe.empty()) return false;
#if defined(_WIN32)
    return fileIsPresent(resolveWindowsExecutable(exe));
#else
    ProcessResult r = runProcess("/usr/bin/env", {"which", exe}, {}, 5000);
    return r.ok();
#endif
}

} // namespace sb
