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

// Which part of the program logged a line: one value per engine module (`engine/<module>`), per tool
// (`tools/<tool>`), plus Game for games/ code and Test for tests. Pick the module the logging file lives in. Logging
// macros take the bare value name (`PLANA_LOG_INFO(Render, ...)`), so an unknown name does not compile.
enum class LogCategory : u8 {
    Core,
    Platform,
    Rhi,
    Render,
    Asset,
    Audio,
    Physics,
    Animation,
    World,
    Gameplay,
    Runtime,
    Agent,
    Cli,
    Cooker,
    DevTools,
    Game,
    Test,
    Count,
};

inline constexpr usize LogCategoryCount = static_cast<usize>(LogCategory::Count);

// What this thread is running when a line is logged. world::SystemScheduler sets it around every system, so a
// line logged from inside a system says which system and which simulation tick it came from.
struct LogContext {
    // "<module>.<system>" while a scheduled system runs on this thread; empty otherwise.
    std::string_view SystemName;
    // Simulation tick of that system run; meaningful only when SystemName is not empty.
    u64 SimTick = 0;
};

// Sets this thread's LogContext for its lifetime and restores the previous one when it ends. SystemName must outlive
// the scope.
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

// This thread's current LogContext (empty SystemName outside a scheduled system).
[[nodiscard]] LogContext GetLogContext() noexcept;

struct LogRecord {
    LogLevel Level = LogLevel::Info;
    LogCategory Category = LogCategory::Core;
    std::string_view Message;
    std::source_location Location;
    u64 TimestampNs = 0;
    u64 ThreadHash = 0;
    // The logging thread's LogContext when the line was logged.
    LogContext Context{};
};

using LogSink = std::function<void(const LogRecord&)>;

class Logger {
public:
    // Lines below a category's minimum level are dropped before they are formatted. Every category starts at Info.
    // SetMinLevel(Level) sets every category; SetMinLevel(Category, Level) sets one.
    static void SetMinLevel(LogLevel Level) noexcept;
    static void SetMinLevel(LogCategory Category, LogLevel Level) noexcept;
    [[nodiscard]] static LogLevel GetMinLevel(LogCategory Category) noexcept;
    [[nodiscard]] static bool IsEnabled(LogLevel Level, LogCategory Category) noexcept;

    static void SetConsoleEnabled(bool Enabled) noexcept;
    [[nodiscard]] static bool IsConsoleEnabled() noexcept;

    static u64 AddSink(LogSink Sink);
    static void RemoveSink(u64 SinkId);
    static void ClearSinks();

    static void Log(
        LogLevel Level,
        LogCategory Category,
        std::string_view Message,
        std::source_location Location = std::source_location::current()
    ) noexcept;

    static std::string_view LevelToString(LogLevel Level) noexcept;
    // The category's enumerator name ("Render").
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
    try {
        const std::string Formatted = std::format(Format, std::forward<Args>(FormatArgs)...);
        Logger::Log(Level, Category, Formatted, Location);
    } catch (...) {
        Logger::Log(Level, Category, "<log format failure>", Location);
    }
}

}  // namespace plana::core

// Category is a bare LogCategory value name: PLANA_LOG_WARN(Physics, "body {} left the world", Id).
#define PLANA_LOG_TRACE(Category, Format, ...) \
    ::plana::core::LogFormatted( \
        ::plana::core::LogLevel::Trace, \
        ::plana::core::LogCategory::Category, \
        std::source_location::current(), \
        Format __VA_OPT__(, ) __VA_ARGS__ \
    )

#define PLANA_LOG_DEBUG(Category, Format, ...) \
    ::plana::core::LogFormatted( \
        ::plana::core::LogLevel::Debug, \
        ::plana::core::LogCategory::Category, \
        std::source_location::current(), \
        Format __VA_OPT__(, ) __VA_ARGS__ \
    )

#define PLANA_LOG_INFO(Category, Format, ...) \
    ::plana::core::LogFormatted( \
        ::plana::core::LogLevel::Info, \
        ::plana::core::LogCategory::Category, \
        std::source_location::current(), \
        Format __VA_OPT__(, ) __VA_ARGS__ \
    )

#define PLANA_LOG_WARN(Category, Format, ...) \
    ::plana::core::LogFormatted( \
        ::plana::core::LogLevel::Warn, \
        ::plana::core::LogCategory::Category, \
        std::source_location::current(), \
        Format __VA_OPT__(, ) __VA_ARGS__ \
    )

#define PLANA_LOG_ERROR(Category, Format, ...) \
    ::plana::core::LogFormatted( \
        ::plana::core::LogLevel::Error, \
        ::plana::core::LogCategory::Category, \
        std::source_location::current(), \
        Format __VA_OPT__(, ) __VA_ARGS__ \
    )

#define PLANA_LOG_FATAL(Category, Format, ...) \
    ::plana::core::LogFormatted( \
        ::plana::core::LogLevel::Fatal, \
        ::plana::core::LogCategory::Category, \
        std::source_location::current(), \
        Format __VA_OPT__(, ) __VA_ARGS__ \
    )
