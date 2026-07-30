#include "services/update_service.h"

#include <algorithm>
#include <cstdio>

#include <json.hpp>

#include "core/http.h"
#include "core/paths.h"
#include "core/process.h"
#include "core/sha256.h"
#include "core/strutil.h"
#include "core/version.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

using nlohmann::json;

namespace sb {
namespace {

const char* platformAssetName() {
#if defined(_WIN32)
    return "sla-buddy-windows-x64.exe";
#elif defined(__APPLE__) && (defined(__aarch64__) || defined(__arm64__))
    return "sla-buddy-macos-arm64";
#elif defined(__APPLE__)
    return "sla-buddy-macos-x64";
#elif defined(__aarch64__)
    return "sla-buddy-linux-arm64";
#else
    return "sla-buddy-linux-x64";
#endif
}

std::string releaseApiUrl() {
    return "https://api.github.com/repos/" + std::string(repositoryName()) + "/releases/latest";
}

std::string allowedDownloadPrefix() {
    return "https://github.com/" + std::string(repositoryName()) + "/releases/download/";
}

std::string stripVersionPrefix(std::string version) {
    version = trim(version);
    if (!version.empty() && (version[0] == 'v' || version[0] == 'V')) version.erase(version.begin());
    return version;
}

std::string jsonString(const json& object, const char* key) {
    if (!object.is_object()) return {};
    auto value = object.find(key);
    return value != object.end() && value->is_string() ? value->get<std::string>() : std::string();
}

long long jsonInteger(const json& object, const char* key) {
    if (!object.is_object()) return 0;
    auto value = object.find(key);
    if (value == object.end() || !value->is_number_integer()) return 0;
    return value->get<long long>();
}

std::string updatePath() {
#if defined(_WIN32)
    return tempDir() + "\\sla-buddy-update.exe";
#else
    return tempDir() + "/sla-buddy-update";
#endif
}

} // namespace

const char* updateStateLabel(UpdateState state) {
    switch (state) {
        case UpdateState::Idle:           return "Not checked yet";
        case UpdateState::Checking:       return "Checking...";
        case UpdateState::UpToDate:       return "Up to date";
        case UpdateState::Available:      return "Update available";
        case UpdateState::Downloading:    return "Downloading...";
        case UpdateState::ReadyToInstall: return "Ready to install";
        case UpdateState::Installing:     return "Installing...";
        case UpdateState::Error:          return "Could not check";
    }
    return "Unknown";
}

UpdateService::UpdateService() {
    state_.currentVersion = currentVersion();
}

UpdateService::~UpdateService() { shutdown(); }

UpdateSnapshot UpdateService::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void UpdateService::joinFinishedWorker() {
    if (worker_.joinable()) worker_.join();
}

void UpdateService::finishWithError(const std::string& message) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.state = UpdateState::Error;
    state_.message = message;
    busy_ = false;
}

void UpdateService::checkNow() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) return;
        busy_ = true;
        state_ = {};
        state_.state = UpdateState::Checking;
        state_.currentVersion = currentVersion();
        state_.message = "Contacting GitHub Releases...";
        downloadUrl_.clear();
        expectedDigest_.clear();
        downloadedPath_.clear();
    }
    joinFinishedWorker();
    worker_ = std::thread([this] {
        HttpRequest request;
        request.url = releaseApiUrl();
        request.timeoutMs = 15000;
        request.headers = {
            "Accept: application/vnd.github+json",
            "X-GitHub-Api-Version: 2022-11-28",
            "User-Agent: SLA-Buddy/" + std::string(currentVersion()),
        };
        HttpResponse response = httpRequest(request);
        if (response.transportOk && response.status == 404) {
            std::lock_guard<std::mutex> lock(mutex_);
            state_.state = UpdateState::UpToDate;
            state_.message = "No public release has been published yet.";
            busy_ = false;
            return;
        }
        if (!response.ok()) {
            finishWithError("GitHub could not be checked: " + response.failureReason());
            return;
        }

        json release;
        try {
            release = json::parse(response.body);
        } catch (const std::exception& e) {
            finishWithError(std::string("GitHub returned an invalid response: ") + e.what());
            return;
        }

        std::string latest = stripVersionPrefix(jsonString(release, "tag_name"));
        std::string page = jsonString(release, "html_url");
        if (latest.empty() || !startsWithCI(page, "https://github.com/" +
                                                     std::string(repositoryName()) + "/releases/")) {
            finishWithError("The latest release did not contain a valid version or page.");
            return;
        }

        std::string assetUrl;
        std::string digest;
        long long size = 0;
        if (release.contains("assets") && release["assets"].is_array()) {
            for (const auto& asset : release["assets"]) {
                if (jsonString(asset, "name") != platformAssetName()) continue;
                assetUrl = jsonString(asset, "browser_download_url");
                digest = jsonString(asset, "digest");
                size = jsonInteger(asset, "size");
                break;
            }
        }

        std::lock_guard<std::mutex> lock(mutex_);
        state_.latestVersion = latest;
        state_.releaseUrl = page;
        state_.releaseNotes = jsonString(release, "body");
        state_.assetName = platformAssetName();
        state_.assetSize = size;
        if (!isVersionNewer(latest, currentVersion())) {
            state_.state = UpdateState::UpToDate;
            state_.message = "You already have the newest published version.";
        } else if (!startsWithCI(assetUrl, allowedDownloadPrefix())) {
            state_.state = UpdateState::Error;
            state_.message = "Version " + latest +
                             " exists, but there is no trusted download for this platform.";
        } else if (!startsWithCI(digest, "sha256:") || digest.size() != 71) {
            state_.state = UpdateState::Error;
            state_.message = "The release is missing its SHA-256 integrity digest.";
        } else {
            downloadUrl_ = assetUrl;
            expectedDigest_ = toLower(digest.substr(7));
            state_.state = UpdateState::Available;
            state_.message = "Version " + latest + " is ready to download.";
        }
        busy_ = false;
    });
}

void UpdateService::download() {
    std::string url;
    std::string digest;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_ || state_.state != UpdateState::Available) return;
        busy_ = true;
        state_.state = UpdateState::Downloading;
        state_.message = "Downloading " + state_.assetName + "...";
        url = downloadUrl_;
        digest = expectedDigest_;
    }
    joinFinishedWorker();
    worker_ = std::thread([this, url, digest] {
        HttpRequest request;
        request.url = url;
        request.timeoutMs = 180000;
        request.headers = {"User-Agent: SLA-Buddy/" + std::string(currentVersion())};
        HttpResponse response = httpRequest(request);
        if (!response.ok()) {
            finishWithError("The update could not be downloaded: " + response.failureReason());
            return;
        }
        if (sha256Hex(response.body) != digest) {
            finishWithError("The downloaded file failed its SHA-256 integrity check.");
            return;
        }
        std::string path = updatePath();
        if (!writeFile(path, response.body)) {
            finishWithError("The verified update could not be written to " + path);
            return;
        }
#if !defined(_WIN32)
        if (::chmod(path.c_str(), 0755) != 0) {
            removeFile(path);
            finishWithError("The downloaded update could not be made executable.");
            return;
        }
#endif
        std::lock_guard<std::mutex> lock(mutex_);
        downloadedPath_ = path;
        state_.state = UpdateState::ReadyToInstall;
        state_.message = "Download verified. Install it when you are ready.";
        busy_ = false;
    });
}

bool UpdateService::installAndRestart(std::string& error) {
    std::string source;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_ || state_.state != UpdateState::ReadyToInstall) {
            error = "no verified update is ready to install";
            return false;
        }
        source = downloadedPath_;
        state_.state = UpdateState::Installing;
        state_.message = "Restarting into the new version...";
    }
    std::string destination = executablePath();
    if (destination.empty()) {
        finishWithError("The path of the running application could not be determined.");
        error = snapshot().message;
        return false;
    }

#if defined(_WIN32)
    std::string script = tempDir() + "\\apply-sla-buddy-update.ps1";
    std::string log = tempDir() + "\\update.log";
    const std::string scriptBody =
        "param([int]$OldProcessId,[string]$Source,[string]$Destination,[string]$Log)\r\n"
        "$ErrorActionPreference='Stop'\r\n"
        "$Backup=\"$Destination.previous\"\r\n"
        "try {\r\n"
        "  Wait-Process -Id $OldProcessId -ErrorAction SilentlyContinue\r\n"
        "  Remove-Item -LiteralPath $Backup -Force -ErrorAction SilentlyContinue\r\n"
        "  Move-Item -LiteralPath $Destination -Destination $Backup -Force\r\n"
        "  Move-Item -LiteralPath $Source -Destination $Destination -Force\r\n"
        "  Start-Process -FilePath $Destination\r\n"
        "  Remove-Item -LiteralPath $Backup -Force -ErrorAction SilentlyContinue\r\n"
        "  'Update installed successfully.' | Set-Content -LiteralPath $Log\r\n"
        "} catch {\r\n"
        "  $Reason=$_.Exception.Message\r\n"
        "  if (Test-Path -LiteralPath $Backup) {\r\n"
        "    Remove-Item -LiteralPath $Destination -Force -ErrorAction SilentlyContinue\r\n"
        "    Move-Item -LiteralPath $Backup -Destination $Destination -Force\r\n"
        "    Start-Process -FilePath $Destination -ErrorAction SilentlyContinue\r\n"
        "  }\r\n"
        "  \"Update failed and was rolled back: $Reason\" | Set-Content -LiteralPath $Log\r\n"
        "}\r\n"
        "Remove-Item -LiteralPath $PSCommandPath -Force -ErrorAction SilentlyContinue\r\n";
    if (!writeFile(script, scriptBody)) {
        finishWithError("The Windows update helper could not be created.");
        error = snapshot().message;
        return false;
    }
    if (!startDetachedHidden(
            "powershell.exe",
            {"-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", script,
             "-OldProcessId", std::to_string((unsigned long)GetCurrentProcessId()),
             "-Source", source, "-Destination", destination, "-Log", log},
            tempDir(), error)) {
        finishWithError(error);
        return false;
    }
#else
    std::string backup = destination + ".previous";
    removeFile(backup);
    if (std::rename(destination.c_str(), backup.c_str()) != 0 ||
        std::rename(source.c_str(), destination.c_str()) != 0) {
        if (fileExists(backup)) std::rename(backup.c_str(), destination.c_str());
        finishWithError("The application file is not writable. Install the release manually.");
        error = snapshot().message;
        return false;
    }
    if (::chmod(destination.c_str(), 0755) != 0 ||
        !startDetachedHidden(destination, {}, "", error)) {
        removeFile(destination);
        std::rename(backup.c_str(), destination.c_str());
        finishWithError(error.empty() ? "The new version could not be started." : error);
        error = snapshot().message;
        return false;
    }
    removeFile(backup);
#endif
    return true;
}

void UpdateService::shutdown() {
    joinFinishedWorker();
}

} // namespace sb
