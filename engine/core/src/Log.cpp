#include "plana/core/Log.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace plana::core {

namespace {

struct SinkEntry {
    u64 Id = 0;
    LogSink Callback;
};

struct LoggerState {
    std::atomic<LogLevel> MinLevel{LogLevel::Info};
    std::atomic<bool> ConsoleEnabled{true};
    std::mutex Mutex;
    u64 NextSinkId = 1;
    std::vector<SinkEntry> Sinks;
};

LoggerState& GetState() {
    static LoggerState State;
    return State;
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
    GetState().MinLevel.store(Level, std::memory_order_relaxed);
}

LogLevel Logger::GetMinLevel() noexcept {
    return GetState().MinLevel.load(std::memory_order_relaxed);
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
        return SinkId == Entry.Id;
    });
}

void Logger::ClearSinks() {
    auto& State = GetState();
    std::scoped_lock Lock(State.Mutex);
    State.Sinks.clear();
}

void Logger::Log(
    LogLevel Level,
    std::string_view Category,
    std::string_view Message,
    std::source_location Location
) noexcept {
    try {
        auto& State = GetState();
        if (Level < State.MinLevel.load(std::memory_order_relaxed)) {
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
                const std::string Line = std::format("[{}][{}] {}\n", LevelToString(Level), Category, Message);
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

}  // namespace plana::core
