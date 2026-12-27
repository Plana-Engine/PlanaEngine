#pragma once

#include <memory>
#include <optional>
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
    u64 EvictedCount = 0;
    u64 OverLimitCount = 0;
};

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
    [[nodiscard]] u64 CountOfLevelAfter(u64 AfterSequence, LogLevel ExactLevel) const;
    [[nodiscard]] u64 GetLastSequence() const;

private:
    struct SharedState;
    std::shared_ptr<SharedState> State;
    u64 SinkId = 0;
};

[[nodiscard]] std::optional<LogLevel> ParseLogLevel(std::string_view Name);

}  // namespace plana::core
