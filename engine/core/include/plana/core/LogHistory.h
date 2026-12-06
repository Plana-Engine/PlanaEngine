#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Types.h"

namespace plana::core {

// One kept log line. Sequence numbers start at 1 and grow by one per line, so a reader asks for "everything after
// the last sequence I saw".
struct LogHistoryEntry {
    u64 Sequence = 0;
    LogLevel Level = LogLevel::Info;
    LogCategory Category = LogCategory::Core;
    std::string Message;
    // "File.cpp:123" (file name only) for warnings and worse; empty otherwise.
    std::string Source;
    // Scheduled system that logged the line ("<module>.<system>"), empty outside a system.
    std::string SystemName;
    // Simulation tick of that system run; meaningful only when SystemName is not empty.
    u64 SimTick = 0;
    u64 TimestampNs = 0;
};

// Lines matching a read: the newest Limit lines after AfterSequence at MinLevel or worse.
struct LogHistoryReadResult {
    std::vector<LogHistoryEntry> Entries;
    // Sequence of the newest line kept (0 when nothing was logged yet), whatever the filter.
    u64 LastSequence = 0;
    // Lines after AfterSequence that the history no longer holds (it keeps only the newest Capacity lines).
    u64 DroppedCount = 0;
    // Matching lines left out because of Limit (the oldest ones are left out).
    u64 OmittedCount = 0;
};

// Keeps the newest log lines of this process in memory (a Logger sink) so tools such as the agent `log.read`
// command can show recent warnings and errors. Thread-safe: any thread may log while another reads. Each instance
// registers its own sink, so several Runtimes in one process each see every line (the Logger is process-global).
class LogHistory {
public:
    static constexpr usize DefaultCapacity = 2000;
    // Longer messages are cut to this many bytes (with "...").
    static constexpr usize MaxMessageBytes = 4000;

    explicit LogHistory(usize InCapacity = DefaultCapacity);
    ~LogHistory();

    LogHistory(const LogHistory&) = delete;
    LogHistory& operator=(const LogHistory&) = delete;
    LogHistory(LogHistory&&) = delete;
    LogHistory& operator=(LogHistory&&) = delete;

    // Adds one line (the sink calls this; tests may call it directly).
    void Add(const LogRecord& Record);

    [[nodiscard]] LogHistoryReadResult Read(u64 AfterSequence, LogLevel MinLevel, usize Limit) const;
    // Number of kept lines after AfterSequence at Level exactly.
    [[nodiscard]] u64 CountAfter(u64 AfterSequence, LogLevel Level) const;
    [[nodiscard]] u64 GetLastSequence() const;

private:
    // Shared with the Logger sink, so a line logged on another thread while this object is destroyed never touches
    // freed memory.
    struct SharedState;
    std::shared_ptr<SharedState> State;
    u64 SinkId = 0;
};

// Parses "trace", "debug", "info", "warn"/"warning", "error", "fatal" (any case). False for anything else.
[[nodiscard]] bool TryParseLogLevel(std::string_view Name, LogLevel& OutLevel);

}  // namespace plana::core
