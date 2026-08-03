#include "core/paths.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits.h>
#include <sstream>
#include <sys/stat.h>
#include <thread>
#include <vector>

#include "core/process.h"
#include "core/strutil.h"

#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <sys/types.h>
#include <unistd.h>
#else
#include <sys/types.h>
#include <unistd.h>
#endif

namespace sb {

std::string envOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback;
    return v;
}

std::string configDir() {
#if defined(_WIN32)
    std::string base = envOr("APPDATA", envOr("USERPROFILE", "."));
    return base + "\\sla-buddy";
#elif defined(__APPLE__)
    std::string home = envOr("HOME", ".");
    return home + "/Library/Application Support/sla-buddy";
#else
    std::string xdg = envOr("XDG_CONFIG_HOME", "");
    if (!xdg.empty()) return xdg + "/sla-buddy";
    return envOr("HOME", ".") + "/.config/sla-buddy";
#endif
}

static char sep() {
#if defined(_WIN32)
    return '\\';
#else
    return '/';
#endif
}

std::string configFile() { return configDir() + sep() + "config.json"; }
std::string layoutFile() { return configDir() + sep() + "imgui.ini"; }

std::string executablePath() {
#if defined(_WIN32)
    std::vector<char> buffer(32768);
    DWORD length = GetModuleFileNameA(nullptr, buffer.data(), (DWORD)buffer.size());
    return length > 0 && length < buffer.size() ? std::string(buffer.data(), length) : std::string();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size + 1);
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
    char resolved[PATH_MAX] = {};
    return realpath(buffer.data(), resolved) ? std::string(resolved) : std::string(buffer.data());
#else
    std::vector<char> buffer(PATH_MAX + 1);
    ssize_t length = readlink("/proc/self/exe", buffer.data(), PATH_MAX);
    return length > 0 ? std::string(buffer.data(), (size_t)length) : std::string();
#endif
}

std::string tempDir() {
    std::string dir = configDir() + sep() + "tmp";
    ensureDir(dir);
    return dir;
}

bool ensureDir(const std::string& path) {
    if (path.empty()) return false;
    // Create parents first so a fresh machine works on the first run.
    std::string current;
    for (size_t i = 0; i < path.size(); ++i) {
        char c = path[i];
        current.push_back(c);
        bool isSep = (c == '/' || c == '\\');
        if (isSep || i + 1 == path.size()) {
            std::string dir = current;
            if (isSep) dir.pop_back();
            if (dir.empty()) continue;
#if defined(_WIN32)
            if (dir.size() == 2 && dir[1] == ':') continue;   // "C:" drive root
            _mkdir(dir.c_str());
#else
            ::mkdir(dir.c_str(), 0700);
#endif
        }
    }
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0;
}

bool writeFile(const std::string& path, const std::string& contents) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(contents.data(), (std::streamsize)contents.size());
    return f.good();
}

bool appendFile(const std::string& path, const std::string& contents) {
    std::ofstream f(path, std::ios::binary | std::ios::app);
    if (!f) return false;
    f.write(contents.data(), (std::streamsize)contents.size());
    return f.good();
}

bool readFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool fileExists(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0;
}

// std::filesystem is the one place this project uses it: a folder watcher needs
// names, sizes and modification times, and hand-writing that twice for Win32 and
// POSIX would be three times the code for the same answer.
bool listFiles(const std::string& directory, std::vector<FileEntry>& out, std::string& error) {
    out.clear();
    std::error_code ec;
    std::filesystem::path root(directory);
    if (!std::filesystem::is_directory(root, ec)) {
        error = directory.empty() ? "no folder is set" : (directory + " is not a folder");
        return false;
    }
    for (std::filesystem::directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        if (ec) {
            error = "could not read " + directory + ": " + ec.message();
            return false;
        }
        std::error_code entryError;
        if (!it->is_regular_file(entryError)) continue;
        FileEntry entry;
        entry.path = it->path().string();
        entry.name = it->path().filename().string();
        // Size and time come from stat rather than from std::filesystem:
        // file_time_type has no portable way to become a time_t before C++20, and
        // a watcher has to be able to say when the file was written.
        struct stat st{};
        if (::stat(entry.path.c_str(), &st) == 0) {
            entry.size = (long long)st.st_size;
            entry.modified = (long long)st.st_mtime;
        }
        out.push_back(std::move(entry));
    }
    std::sort(out.begin(), out.end(),
              [](const FileEntry& a, const FileEntry& b) { return a.name < b.name; });
    return true;
}

void removeFile(const std::string& path) { std::remove(path.c_str()); }

std::string resolveSecret(const std::string& value) {
    std::string v = trim(value);
    if (startsWithCI(v, "env:")) return envOr(v.substr(4).c_str(), "");
    return value;
}

void openInFileManager(const std::string& path) {
#if defined(_WIN32)
    ShellExecuteA(nullptr, "open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    std::string cmd = "open \"" + path + "\" >/dev/null 2>&1 &";
    (void)std::system(cmd.c_str());
#else
    std::string cmd = "xdg-open \"" + path + "\" >/dev/null 2>&1 &";
    (void)std::system(cmd.c_str());
#endif
}

bool openUrl(const std::string& url) {
    std::string address = trim(url);
    if (!startsWithCI(address, "http://") && !startsWithCI(address, "https://")) return false;
    // Printable ASCII only. A browser needs nothing else from a URL, and it
    // keeps quoting and command lines out of the discussion entirely.
    for (unsigned char c : address)
        if (c <= 0x20 || c >= 0x7f) return false;

#if defined(_WIN32)
    HINSTANCE result = ShellExecuteA(nullptr, "open", address.c_str(), nullptr, nullptr,
                                     SW_SHOWNORMAL);
    return (INT_PTR)result > 32;
#else
    // The helper is launched on a thread of its own: xdg-open normally returns
    // at once, but on a desktop without a portal it can sit there, and the
    // interface must not stop drawing because of it.
    const char* helper =
#if defined(__APPLE__)
        "open";
#else
        "xdg-open";
#endif
    std::thread([helper, address] { runProcess(helper, {address}, {}, 15000); }).detach();
    return true;
#endif
}

} // namespace sb
