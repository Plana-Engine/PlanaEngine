#include "plana/core/Log.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"

namespace plana::core {

namespace {

struct SinkEntry {
    u64 Id = 0;
    LogSink Callback;
};

struct LoggerState {
    // Indexed by LogCategory; every entry starts at Info (set in GetState).
    std::array<std::atomic<LogLevel>, LogCategoryCount> MinLevels{};
    std::atomic<bool> ConsoleEnabled{true};
    std::mutex Mutex;
    u64 NextSinkId = 1;
    std::vector<SinkEntry> Sinks;
};

LoggerState& CreateState() {
    static LoggerState State;
    for (std::atomic<LogLevel>& MinLevel : State.MinLevels) {
        MinLevel.store(LogLevel::Info, std::memory_order_relaxed);
    }
    return State;
}

LoggerState& GetState() {
    static LoggerState& State = CreateState();
    return State;
}

usize CategoryIndex(LogCategory Category) noexcept {
    const usize Index = static_cast<usize>(Category);
    return Index < LogCategoryCount ? Index : 0u;
}

thread_local LogContext CurrentLogContext{};

}  // namespace

LogContextScope::LogContextScope(std::string_view SystemName, u64 SimTick) noexcept
    : Previous(CurrentLogContext) {
    CurrentLogContext = LogContext{.SystemName = SystemName, .SimTick = SimTick};
}

LogContextScope::~LogContextScope() noexcept {
    CurrentLogContext = Previous;
}

LogContext GetLogContext() noexcept {
    return CurrentLogContext;
}

void Logger::SetMinLevel(LogLevel Level) noexcept {
    for (std::atomic<LogLevel>& MinLevel : GetState().MinLevels) {
        MinLevel.store(Level, std::memory_order_relaxed);
    }
}

void Logger::SetMinLevel(LogCategory Category, LogLevel Level) noexcept {
    GetState().MinLevels[CategoryIndex(Category)].store(Level, std::memory_order_relaxed);
}

LogLevel Logger::GetMinLevel(LogCategory Category) noexcept {
    return GetState().MinLevels[CategoryIndex(Category)].load(std::memory_order_relaxed);
}

bool Logger::IsEnabled(LogLevel Level, LogCategory Category) noexcept {
    return Level != LogLevel::Off && Level >= GetMinLevel(Category);
}

void Logger::SetConsoleEnabled(bool Enabled) noexcept {
    GetState().ConsoleEnabled.store(Enabled, std::memory_order_relaxed);
}

bool Logger::IsConsoleEnabled() noexcept {
    return GetState().ConsoleEnabled.load(std::memory_order_relaxed);
}

u64 Logger::AddSink(LogSink Sink) {
    auto& State = GetState();
    std::scoped_lock Lock(State.Mutex);
    const u64 Id = State.NextSinkId++;
    State.Sinks.push_back(SinkEntry{.Id = Id, .Callback = std::move(Sink)});
    return Id;
}

void Logger::RemoveSink(u64 SinkId) {
    auto& State = GetState();
    std::scoped_lock Lock(State.Mutex);
    std::erase_if(State.Sinks, [SinkId](const SinkEntry& Entry) {
        return Entry.Id == SinkId;
    });
}

void Logger::ClearSinks() {
    auto& State = GetState();
    std::scoped_lock Lock(State.Mutex);
    State.Sinks.clear();
}

void Logger::Log(
    LogLevel Level,
    LogCategory Category,
    std::string_view Message,
    std::source_location Location
) noexcept {
    try {
        auto& State = GetState();
        if (!IsEnabled(Level, Category)) {
            return;
        }

        const auto Now = std::chrono::steady_clock::now().time_since_epoch();
        const u64 TimestampNs = static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(Now).count());
        const u64 ThreadHash = static_cast<u64>(std::hash<std::thread::id>{}(std::this_thread::get_id()));

        const LogRecord Record{
            .Level = Level,
            .Category = Category,
            .Message = Message,
            .Location = Location,
            .TimestampNs = TimestampNs,
            .ThreadHash = ThreadHash,
            .Context = CurrentLogContext,
        };

        std::vector<LogSink> SinksSnapshot;
        {
            std::scoped_lock Lock(State.Mutex);
            if (State.ConsoleEnabled.load(std::memory_order_relaxed)) {
                FILE* Stream = (Level >= LogLevel::Warn) ? stderr : stdout;
                const std::string Line =
                    std::format("[{}][{}] {}\n", LevelToString(Level), CategoryToString(Category), Message);
                std::fwrite(Line.data(), 1, Line.size(), Stream);
                std::fflush(Stream);
            }
            SinksSnapshot.reserve(State.Sinks.size());
            for (const auto& Entry : State.Sinks) {
                SinksSnapshot.push_back(Entry.Callback);
            }
        }

        for (const auto& Sink : SinksSnapshot) {
            if (Sink) {
                Sink(Record);
            }
        }
    } catch (...) {
        std::fputs("[ERROR][Log] Exception inside Logger::Log\n", stderr);
    }
}

std::string_view Logger::LevelToString(LogLevel Level) noexcept {
    switch (Level) {
        case LogLevel::Trace:
            return "TRACE";
        case LogLevel::Debug:
            return "DEBUG";
        case LogLevel::Info:
            return "INFO";
        case LogLevel::Warn:
            return "WARN";
        case LogLevel::Error:
            return "ERROR";
        case LogLevel::Fatal:
            return "FATAL";
        case LogLevel::Off:
            return "OFF";
    }
    return "UNKNOWN";
}

std::string_view Logger::CategoryToString(LogCategory Category) noexcept {
    return EnumName(Category);
}

}  // namespace plana::core
