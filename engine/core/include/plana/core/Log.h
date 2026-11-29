#pragma once

#include <format>
#include <functional>
#include <source_location>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

enum class LogLevel : u8 {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Fatal = 5,
    Off = 6,
};

struct LogRecord {
    LogLevel Level = LogLevel::Info;
    std::string_view Category;
    std::string_view Message;
    std::source_location Location;
    u64 TimestampNs = 0;
    u64 ThreadHash = 0;
};

using LogSink = std::function<void(const LogRecord&)>;

class Logger {
public:
    static void SetMinLevel(LogLevel Level) noexcept;
    static LogLevel GetMinLevel() noexcept;

    static void SetConsoleEnabled(bool Enabled) noexcept;
    static bool IsConsoleEnabled() noexcept;

    static u64 AddSink(LogSink Sink);
    static void RemoveSink(u64 SinkId);
    static void ClearSinks();

    static void Log(LogLevel Level, std::string_view Category, std::string_view Message,
                    std::source_location Location = std::source_location::current()) noexcept;

    static std::string_view LevelToString(LogLevel Level) noexcept;
};

template <typename... Args>
void LogFormatted(LogLevel Level, std::string_view Category, std::source_location Location,
                  std::format_string<Args...> Fmt, Args&&... FormatArgs) noexcept {
    if (Level < Logger::GetMinLevel()) {
        return;
    }
    try {
        const std::string Formatted = std::format(Fmt, std::forward<Args>(FormatArgs)...);
        Logger::Log(Level, Category, Formatted, Location);
    } catch (...) {
        Logger::Log(Level, Category, "<log format failure>", Location);
    }
}

}  // namespace plana::core

#define PLANA_LOG_TRACE(Category, Fmt, ...)                                 \
    ::plana::core::LogFormatted(::plana::core::LogLevel::Trace, (Category), \
                                std::source_location::current(), Fmt __VA_OPT__(, ) __VA_ARGS__)

#define PLANA_LOG_DEBUG(Category, Fmt, ...)                                 \
    ::plana::core::LogFormatted(::plana::core::LogLevel::Debug, (Category), \
                                std::source_location::current(), Fmt __VA_OPT__(, ) __VA_ARGS__)

#define PLANA_LOG_INFO(Category, Fmt, ...)                                 \
    ::plana::core::LogFormatted(::plana::core::LogLevel::Info, (Category), \
                                std::source_location::current(), Fmt __VA_OPT__(, ) __VA_ARGS__)

#define PLANA_LOG_WARN(Category, Fmt, ...)                                 \
    ::plana::core::LogFormatted(::plana::core::LogLevel::Warn, (Category), \
                                std::source_location::current(), Fmt __VA_OPT__(, ) __VA_ARGS__)

#define PLANA_LOG_ERROR(Category, Fmt, ...)                                 \
    ::plana::core::LogFormatted(::plana::core::LogLevel::Error, (Category), \
                                std::source_location::current(), Fmt __VA_OPT__(, ) __VA_ARGS__)

#define PLANA_LOG_FATAL(Category, Fmt, ...)                                 \
    ::plana::core::LogFormatted(::plana::core::LogLevel::Fatal, (Category), \
                                std::source_location::current(), Fmt __VA_OPT__(, ) __VA_ARGS__)
