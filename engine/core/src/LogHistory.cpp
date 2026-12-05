#include "plana/core/LogHistory.h"

#include <algorithm>
#include <deque>
#include <format>
#include <mutex>
#include <string_view>

#include "plana/core/AsciiText.h"

namespace plana::core {

namespace {

[[nodiscard]] std::string_view FileNameOnly(std::string_view Path) {
    const usize Slash = Path.find_last_of("/\\");
    return (Slash == std::string_view::npos) ? Path : Path.substr(Slash + 1u);
}

}  // namespace

struct LogHistory::SharedState {
    std::mutex Mutex;
    std::deque<LogHistoryEntry> Entries;
    usize Capacity = DefaultCapacity;
    u64 NextSequence = 1;

    void Add(const LogRecord& Record);
};

LogHistory::LogHistory(usize InCapacity)
    : State(std::make_shared<SharedState>()) {
    State->Capacity = std::max<usize>(InCapacity, 1u);
    SinkId = Logger::AddSink([Shared = State](const LogRecord& Record) {
        Shared->Add(Record);
    });
}

LogHistory::~LogHistory() {
    Logger::RemoveSink(SinkId);
}

void LogHistory::Add(const LogRecord& Record) {
    State->Add(Record);
}

void LogHistory::SharedState::Add(const LogRecord& Record) {
    LogHistoryEntry Entry{
        .Sequence = 0,
        .Level = Record.Level,
        .Category = std::string(Record.Category),
        .Message = std::string(Record.Message.substr(0, MaxMessageBytes)),
        .Source = {},
        .SystemName = std::string(Record.Context.SystemName),
        .SimTick = Record.Context.SystemName.empty() ? 0 : Record.Context.SimTick,
        .TimestampNs = Record.TimestampNs,
    };
    if (Record.Message.size() > MaxMessageBytes) {
        Entry.Message += "...";
    }
    if (Record.Level >= LogLevel::Warn && Record.Location.file_name() != nullptr &&
        Record.Location.file_name()[0] != '\0') {
        Entry.Source = std::format("{}:{}", FileNameOnly(Record.Location.file_name()), Record.Location.line());
    }

    std::scoped_lock Lock(Mutex);
    Entry.Sequence = NextSequence;
    NextSequence += 1u;
    Entries.push_back(std::move(Entry));
    while (Entries.size() > Capacity) {
        Entries.pop_front();
    }
}

LogHistoryReadResult LogHistory::Read(u64 AfterSequence, LogLevel MinLevel, usize Limit) const {
    LogHistoryReadResult Result;
    std::scoped_lock Lock(State->Mutex);
    const std::deque<LogHistoryEntry>& Entries = State->Entries;
    Result.LastSequence = State->NextSequence - 1u;
    if (Entries.empty()) {
        return Result;
    }
    const u64 OldestKept = Entries.front().Sequence;
    if (OldestKept > AfterSequence + 1u) {
        Result.DroppedCount = OldestKept - (AfterSequence + 1u);
    }
    // Walk back from the newest line so Limit keeps the most recent matches.
    for (auto Iterator = Entries.rbegin(); Iterator != Entries.rend() && Iterator->Sequence > AfterSequence;
         ++Iterator) {
        if (Iterator->Level < MinLevel) {
            continue;
        }
        if (Result.Entries.size() < Limit) {
            Result.Entries.push_back(*Iterator);
        } else {
            ++Result.OmittedCount;
        }
    }
    std::ranges::reverse(Result.Entries);
    return Result;
}

u64 LogHistory::CountAfter(u64 AfterSequence, LogLevel Level) const {
    std::scoped_lock Lock(State->Mutex);
    const std::deque<LogHistoryEntry>& Entries = State->Entries;
    u64 Count = 0;
    for (auto Iterator = Entries.rbegin(); Iterator != Entries.rend() && Iterator->Sequence > AfterSequence;
         ++Iterator) {
        if (Iterator->Level == Level) {
            ++Count;
        }
    }
    return Count;
}

u64 LogHistory::GetLastSequence() const {
    std::scoped_lock Lock(State->Mutex);
    const u64 LastSequence = State->NextSequence - 1u;
    return LastSequence;
}

bool TryParseLogLevel(std::string_view Name, LogLevel& OutLevel) {
    const std::string Lower = ToLowerAscii(Name);
    if (Lower == "trace") {
        OutLevel = LogLevel::Trace;
    } else if (Lower == "debug") {
        OutLevel = LogLevel::Debug;
    } else if (Lower == "info") {
        OutLevel = LogLevel::Info;
    } else if (Lower == "warn" || Lower == "warning") {
        OutLevel = LogLevel::Warn;
    } else if (Lower == "error") {
        OutLevel = LogLevel::Error;
    } else if (Lower == "fatal") {
        OutLevel = LogLevel::Fatal;
    } else {
        return false;
    }
    return true;
}

}  // namespace plana::core
