#pragma once

#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

class Profiler {
public:
    static void MarkFrameEnd(const char* FrameName = nullptr) noexcept;
    static void SetThreadName(const char* ThreadName) noexcept;
    static void PlotValue(const char* PlotName, f64 Value) noexcept;
};

#if defined(PLANA_ENABLE_TRACY)

// Static zone source location. Layout-compatible with Tracy's `___tracy_source_location_data`
// (verified by static_asserts in Profiler.cpp) so scopes register once instead of allocating a
// dynamic source location on every entry. Instances must have static storage duration.
struct ProfileSourceLocation {
    const char* Name;
    const char* Function;
    const char* File;
    u32 Line;
    u32 Color;
};

class ProfileScopeGuard {
public:
    explicit ProfileScopeGuard(const ProfileSourceLocation* Location) noexcept;
    // A zone named at run time (a system's name): Tracy copies the name, so it costs an allocation per entry.
    ProfileScopeGuard(std::string_view Name, const char* Function, const char* File, u32 Line) noexcept;
    ~ProfileScopeGuard() noexcept;

    ProfileScopeGuard(const ProfileScopeGuard&) = delete;
    ProfileScopeGuard& operator=(const ProfileScopeGuard&) = delete;

private:
    struct RawZoneContext {
        u32 Id = 0;
        i32 Active = 0;
    };
    RawZoneContext Context{};
};

#define PLANA_PROFILE_CONCAT_INNER(A, B) A##B
#define PLANA_PROFILE_CONCAT(A, B) PLANA_PROFILE_CONCAT_INNER(A, B)

#define PLANA_PROFILE_FRAME() ::plana::core::Profiler::MarkFrameEnd(nullptr)
#define PLANA_PROFILE_SCOPE_COLOR(ZoneNameLiteral, ColorHex) \
    static const ::plana::core::ProfileSourceLocation PLANA_PROFILE_CONCAT(ProfileLocation, __LINE__){ \
        (ZoneNameLiteral), \
        __func__, \
        __FILE__, \
        static_cast<::plana::u32>(__LINE__), \
        static_cast<::plana::u32>(ColorHex) \
    }; \
    ::plana::core::ProfileScopeGuard PLANA_PROFILE_CONCAT(ProfileGuard, __LINE__)( \
        &PLANA_PROFILE_CONCAT(ProfileLocation, __LINE__) \
    )
#define PLANA_PROFILE_SCOPE(ZoneNameLiteral) PLANA_PROFILE_SCOPE_COLOR(ZoneNameLiteral, 0u)
#define PLANA_PROFILE_SCOPE_TEXT(ZoneNameText) \
    ::plana::core::ProfileScopeGuard PLANA_PROFILE_CONCAT(ProfileGuard, __LINE__)( \
        (ZoneNameText), \
        __func__, \
        __FILE__, \
        static_cast<::plana::u32>(__LINE__) \
    )
#define PLANA_PROFILE_THREAD(ThreadNameLiteral) ::plana::core::Profiler::SetThreadName(ThreadNameLiteral)
#define PLANA_PROFILE_PLOT(PlotNameLiteral, ValueExpression) \
    ::plana::core::Profiler::PlotValue((PlotNameLiteral), static_cast<::plana::f64>(ValueExpression))

#else

#define PLANA_PROFILE_FRAME() ((void)0)
#define PLANA_PROFILE_SCOPE(ZoneNameLiteral) ((void)(ZoneNameLiteral))
#define PLANA_PROFILE_SCOPE_TEXT(ZoneNameText) ((void)(ZoneNameText))
#define PLANA_PROFILE_SCOPE_COLOR(ZoneNameLiteral, ColorHex) ((void)(ZoneNameLiteral), (void)(ColorHex))
#define PLANA_PROFILE_THREAD(ThreadNameLiteral) ((void)(ThreadNameLiteral))
#define PLANA_PROFILE_PLOT(PlotNameLiteral, ValueExpression) ((void)(PlotNameLiteral), (void)(ValueExpression))

#endif

}  // namespace plana::core
