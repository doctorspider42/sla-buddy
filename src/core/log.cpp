#include "core/log.h"

#include <cstdio>

#include "core/strutil.h"

namespace sb {

Log& Log::instance() {
    static Log log;
    return log;
}

void Log::write(LogLevel level, std::string source, std::string message) {
    LogEntry e;
    e.level = level;
    e.time = clockHM();
    e.source = std::move(source);
    e.message = std::move(message);

    // Mirror to stderr so a crash still leaves a trace in the terminal.
    fprintf(stderr, "[%s] %-5s %-14s %s\n", e.time.c_str(), toString(level), e.source.c_str(),
            e.message.c_str());

    std::lock_guard<std::mutex> lock(mutex_);
    entries_.push_back(std::move(e));
    while (entries_.size() > kMaxEntries) entries_.pop_front();
    ++revision_;
}

std::vector<LogEntry> Log::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return {entries_.begin(), entries_.end()};
}

void Log::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    ++revision_;
}

uint64_t Log::revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

const char* toString(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "?";
}

} // namespace sb
