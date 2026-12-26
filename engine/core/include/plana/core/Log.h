#pragma once

#include <format>
#include <functional>
#include <source_location>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

enum class LogLevel : u8 {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
    Fatal = 4,
    Off = 5,
};

enum class LogCategory : u8 {
    Core,
    Platform,
    Rhi,
    Render,
    Asset,
    Audio,
    Video,
    Physics,
    Animation,
    Particles,
    Navigation,
    Ai,
    Water,
    Weather,
    Net,
    World,
    Gameplay,
    Runtime,
    Agent,
    Launch,
    Cli,
    Cooker,
    Launcher,
    Editor,
    Ui,
    Game,
    Test,
    Count,
};

inline constexpr usize LogCategoryCount = static_cast<usize>(LogCategory::Count);

struct LogContext {
    std::string_view SystemName;
    u64 SimTick = 0;
};

class LogContextScope {
public:
    LogContextScope(std::string_view SystemName, u64 SimTick) noexcept;
    ~LogContextScope() noexcept;

    LogContextScope(const LogContextScope&) = delete;
    LogContextScope& operator=(const LogContextScope&) = delete;
    LogContextScope(LogContextScope&&) = delete;
    LogContextScope& operator=(LogContextScope&&) = delete;

private:
    LogContext Previous{};
};

[[nodiscard]] LogContext GetLogContext() noexcept;

struct LogRecord {
    LogLevel Level = LogLevel::Info;
    LogCategory Category = LogCategory::Core;
    std::string_view Message;
    std::source_location Location;
    u64 TimestampNs = 0;
    u64 ThreadHash = 0;
    LogContext Context{};
};

using LogSink = std::function<void(const LogRecord&)>;

class Logger {
public:
    static void SetMinLevel(LogLevel Level) noexcept;
    static void SetMinLevel(LogCategory Category, LogLevel Level) noexcept;
    [[nodiscard]] static LogLevel GetMinLevel(LogCategory Category) noexcept;
    [[nodiscard]] static bool IsEnabled(LogLevel Level, LogCategory Category) noexcept;

    static void SetConsoleEnabled(bool Enabled) noexcept;
    [[nodiscard]] static bool IsConsoleEnabled() noexcept;

    static u64 AddSink(LogSink Sink);
    static void RemoveSink(u64 SinkId);

    static void Log(
        LogLevel Level,
        LogCategory Category,
        std::string_view Message,
        std::source_location Location = std::source_location::current()
    ) noexcept;

    static std::string_view LevelToString(LogLevel Level) noexcept;
    [[nodiscard]] static std::string_view CategoryToString(LogCategory Category) noexcept;
};

template <typename... Args>
void LogFormatted(
    LogLevel Level,
    LogCategory Category,
    std::source_location Location,
    std::format_string<Args...> Format,
    Args&&... FormatArgs
) noexcept {
    if (!Logger::IsEnabled(Level, Category)) {
        return;
    }
    const std::string Formatted = std::format(Format, std::forward<Args>(FormatArgs)...);
    Logger::Log(Level, Category, Formatted, Location);
}

}  // namespace plana::core

#define PLANA_LOG_IN_CATEGORY(Level, Category, Format, ...) \
    ::plana::core::LogFormatted( \
        ::plana::core::LogLevel::Level, \
        ::plana::core::LogCategory::Category, \
        std::source_location::current(), \
        Format __VA_OPT__(, ) __VA_ARGS__ \
    )

#define PLANA_LOG_DEBUG(Format, ...) PLANA_LOG_IN_CATEGORY(Debug, PLANA_LOG_CATEGORY, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_LOG_INFO(Format, ...) PLANA_LOG_IN_CATEGORY(Info, PLANA_LOG_CATEGORY, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_LOG_WARN(Format, ...) PLANA_LOG_IN_CATEGORY(Warn, PLANA_LOG_CATEGORY, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_LOG_ERROR(Format, ...) PLANA_LOG_IN_CATEGORY(Error, PLANA_LOG_CATEGORY, Format __VA_OPT__(, ) __VA_ARGS__)
#define PLANA_LOG_FATAL(Format, ...) PLANA_LOG_IN_CATEGORY(Fatal, PLANA_LOG_CATEGORY, Format __VA_OPT__(, ) __VA_ARGS__)
