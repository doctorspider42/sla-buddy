#pragma once

#include <mutex>
#include <string>
#include <thread>

namespace sb {

enum class UpdateState {
    Idle,
    Checking,
    UpToDate,
    Available,
    Downloading,
    ReadyToInstall,
    Installing,
    Error,
};

struct UpdateSnapshot {
    UpdateState state = UpdateState::Idle;
    std::string currentVersion;
    std::string latestVersion;
    std::string message;
    std::string releaseNotes;
    std::string releaseUrl;
    std::string assetName;
    long long assetSize = 0;
};

class UpdateService {
public:
    UpdateService();
    ~UpdateService();

    UpdateSnapshot snapshot() const;
    void checkNow();
    void download();

    // Replaces the current binary and starts the new version. On Windows a
    // hidden helper waits for this process to exit first.
    bool installAndRestart(std::string& error);
    void shutdown();

private:
    void finishWithError(const std::string& message);
    void joinFinishedWorker();

    mutable std::mutex mutex_;
    std::thread worker_;
    UpdateSnapshot state_;
    std::string downloadUrl_;
    std::string expectedDigest_;
    std::string downloadedPath_;
    bool busy_ = false;
};

const char* updateStateLabel(UpdateState state);

} // namespace sb
