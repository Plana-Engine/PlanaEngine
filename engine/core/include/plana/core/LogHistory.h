#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Types.h"

namespace plana::core {

struct LogHistoryEntry {
    u64 Sequence = 0;
    LogLevel Level = LogLevel::Info;
    LogCategory Category = LogCategory::Core;
    std::string Message;
    std::string Source;
    std::string SystemName;
    u64 SimTick = 0;
    u64 TimestampNs = 0;
};

struct LogHistoryReadResult {
    std::vector<LogHistoryEntry> Entries;
    u64 LastSequence = 0;
    u64 DroppedCount = 0;
    u64 OmittedCount = 0;
};

// Keeps the newest log lines of this process in memory (a Logger sink) so tools such as the agent `log_read`
// command can show recent warnings and errors. Thread-safe: any thread may log while another reads. Each instance
// registers its own sink, so several Runtimes in one process each see every line (the Logger is process-global).
class LogHistory {
public:
    static constexpr usize DefaultCapacity = 2000;
    static constexpr usize MaxMessageBytes = 4000;

    explicit LogHistory(usize InCapacity = DefaultCapacity);
    ~LogHistory();

    LogHistory(const LogHistory&) = delete;
    LogHistory& operator=(const LogHistory&) = delete;
    LogHistory(LogHistory&&) = delete;
    LogHistory& operator=(LogHistory&&) = delete;

    void Add(const LogRecord& Record);

    [[nodiscard]] LogHistoryReadResult Read(u64 AfterSequence, LogLevel MinLevel, usize Limit) const;
    [[nodiscard]] u64 CountAfter(u64 AfterSequence, LogLevel Level) const;
    [[nodiscard]] u64 GetLastSequence() const;

private:
    // Shared with the Logger sink, so a line logged on another thread while this object is destroyed never touches
    // freed memory.
    struct SharedState;
    std::shared_ptr<SharedState> State;
    u64 SinkId = 0;
};

[[nodiscard]] bool TryParseLogLevel(std::string_view Name, LogLevel& OutLevel);

}  // namespace plana::core
