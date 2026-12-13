#pragma once

#include <cstdlib>
#include <format>
#include <functional>
#include <source_location>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

enum class AssertionAction : u8 {
    Abort = 0,
    Ignore = 1,
};

struct AssertionInfo {
    std::string_view Expression;
    std::string_view Message;
    std::source_location Location;
};

using AssertionHandler = std::function<AssertionAction(const AssertionInfo&)>;

void SetAssertionHandler(AssertionHandler Handler);
void ResetAssertionHandler();

AssertionAction ReportAssertionFailure(
    std::string_view Expression,
    std::string_view Message,
    std::source_location Location = std::source_location::current()
) noexcept;

template <typename... Args>
AssertionAction ReportAssertionFailureFormatted(
    std::string_view Expression,
    std::source_location Location,
    std::format_string<Args...> Format,
    Args&&... FormatArgs
) noexcept {
    try {
        const std::string Formatted = std::format(Format, std::forward<Args>(FormatArgs)...);
        return ReportAssertionFailure(Expression, Formatted, Location);
    } catch (...) {
        return ReportAssertionFailure(Expression, "<assert format failure>", Location);
    }
}

inline AssertionAction ReportAssertionFailureFormatted(
    std::string_view Expression,
    std::source_location Location
) noexcept {
    return ReportAssertionFailure(Expression, {}, Location);
}

}  // namespace plana::core

#if defined(_MSC_VER)
#define PLANA_DEBUG_BREAK() __debugbreak()
#elif defined(__clang__) || defined(__GNUC__)
#define PLANA_DEBUG_BREAK() __builtin_trap()
#else
#define PLANA_DEBUG_BREAK() std::abort()
#endif

#define PLANA_VERIFY(Expression, ...) \
    do { \
        if (!(Expression)) [[unlikely]] { \
            const auto Action = ::plana::core::ReportAssertionFailureFormatted( \
                #Expression, \
                std::source_location::current() __VA_OPT__(, ) __VA_ARGS__ \
            ); \
            if (Action == ::plana::core::AssertionAction::Abort) { \
                PLANA_DEBUG_BREAK(); \
                std::abort(); \
            } \
        } \
    } while (false)

#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
#define PLANA_ASSERT(Expression, ...) PLANA_VERIFY(Expression __VA_OPT__(, ) __VA_ARGS__)
#else
#define PLANA_ASSERT(Expression, ...) \
    do { \
        (void)sizeof(Expression); \
    } while (false)
#endif
