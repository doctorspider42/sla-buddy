#pragma once
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace sb {

enum class LogLevel { Debug, Info, Warn, Error };

struct LogEntry {
    LogLevel level = LogLevel::Info;
    std::string time;
    std::string source;   // "email", "engine", "ai/openai", ...
    std::string message;
};

// Process-wide ring buffer of log entries. Thread-safe: services and the
// engine write from worker threads while the UI reads a snapshot each frame.
class Log {
public:
    static Log& instance();

    void write(LogLevel level, std::string source, std::string message);
    void debug(std::string source, std::string message) { write(LogLevel::Debug, std::move(source), std::move(message)); }
    void info(std::string source, std::string message) { write(LogLevel::Info, std::move(source), std::move(message)); }
    void warn(std::string source, std::string message) { write(LogLevel::Warn, std::move(source), std::move(message)); }
    void error(std::string source, std::string message) { write(LogLevel::Error, std::move(source), std::move(message)); }

    std::vector<LogEntry> snapshot() const;
    void clear();
    uint64_t revision() const;   // bumped on every write, lets the UI auto-scroll

private:
    Log() = default;
    mutable std::mutex mutex_;
    std::deque<LogEntry> entries_;
    uint64_t revision_ = 0;
    static constexpr size_t kMaxEntries = 4000;
};

const char* toString(LogLevel level);

} // namespace sb

#define SB_LOG_INFO(src, msg)  ::sb::Log::instance().info((src), (msg))
#define SB_LOG_WARN(src, msg)  ::sb::Log::instance().warn((src), (msg))
#define SB_LOG_ERROR(src, msg) ::sb::Log::instance().error((src), (msg))
#define SB_LOG_DEBUG(src, msg) ::sb::Log::instance().debug((src), (msg))
