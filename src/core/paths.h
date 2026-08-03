#pragma once
#include <string>
#include <vector>

namespace sb {

// %APPDATA%/sla-buddy on Windows, ~/Library/Application Support/sla-buddy on
// macOS, $XDG_CONFIG_HOME/sla-buddy (or ~/.config/sla-buddy) on Linux.
std::string configDir();
std::string configFile();       // <configDir>/config.json
std::string layoutFile();       // <configDir>/imgui.ini
std::string tempDir();          // scratch dir used for curl payloads
std::string executablePath();    // absolute path of the running SLA Buddy binary

bool ensureDir(const std::string& path);
bool writeFile(const std::string& path, const std::string& contents);
bool appendFile(const std::string& path, const std::string& contents);
bool readFile(const std::string& path, std::string& out);
bool fileExists(const std::string& path);
void removeFile(const std::string& path);

// One file in a watched folder.
struct FileEntry {
    std::string path;
    std::string name;
    long long size = 0;
    long long modified = 0;    // seconds since the epoch, as stat reports them
};

// Regular files in `directory`, sorted by name. False leaves a readable reason
// in `error` - a folder that does not exist is a configuration mistake worth
// reporting on the node, not an empty result.
bool listFiles(const std::string& directory, std::vector<FileEntry>& out, std::string& error);
std::string envOr(const char* name, const std::string& fallback);

// Resolves values like "env:OPENAI_API_KEY" to the environment variable, so
// secrets do not have to live in config.json. Anything else is returned as-is.
std::string resolveSecret(const std::string& value);

void openInFileManager(const std::string& path);

// Opens an address in the user's browser. Only plain http/https URLs are
// accepted - anything else is refused rather than handed to the platform, so a
// value that ended up here from a configuration file cannot start a program.
// False means the address was rejected or the browser could not be started.
bool openUrl(const std::string& url);

} // namespace sb
