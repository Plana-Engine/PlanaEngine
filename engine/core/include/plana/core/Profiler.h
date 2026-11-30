#pragma once

#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

class Profiler {
public:
    [[nodiscard]] static constexpr bool IsCompileTimeEnabled() noexcept {
#if defined(PLANA_ENABLE_TRACY)
        return true;
#else
        return false;
#endif
    }

    static void MarkFrameEnd(const char* FrameName = nullptr) noexcept;
    static void SetThreadName(const char* ThreadName) noexcept;
    static void PlotValue(const char* PlotName, f64 Value) noexcept;
    static void PlotValueInt(const char* PlotName, i64 Value) noexcept;
    static void EmitMessage(std::string_view Text) noexcept;
};

#if defined(PLANA_ENABLE_TRACY)

class ProfileScopeGuard {
public:
    ProfileScopeGuard(
        const char* ZoneName,
        const char* FunctionName,
        const char* FileName,
        u32 LineNumber,
        u32 ColorRgb = 0
    ) noexcept;
    ~ProfileScopeGuard() noexcept;

    ProfileScopeGuard(const ProfileScopeGuard&) = delete;
    ProfileScopeGuard& operator=(const ProfileScopeGuard&) = delete;

    void SetDynamicText(std::string_view Text) noexcept;

private:
    struct RawZoneCtx {
        u32 Id = 0;
        i32 Active = 0;
    };
    RawZoneCtx Ctx{};
};

#define PLANA_PROFILE_CONCAT_INNER(A, B) A##B
#define PLANA_PROFILE_CONCAT(A, B) PLANA_PROFILE_CONCAT_INNER(A, B)

#define PLANA_PROFILE_FRAME() ::plana::core::Profiler::MarkFrameEnd(nullptr)
#define PLANA_PROFILE_SCOPE(ZoneNameLiteral) \
    ::plana::core::ProfileScopeGuard PLANA_PROFILE_CONCAT(ProfileGuard, __LINE__)( \
        (ZoneNameLiteral), \
        __func__, \
        __FILE__, \
        static_cast<::plana::u32>(__LINE__), \
        0u \
    )
#define PLANA_PROFILE_SCOPE_COLOR(ZoneNameLiteral, ColorHex) \
    ::plana::core::ProfileScopeGuard PLANA_PROFILE_CONCAT(ProfileGuard, __LINE__)( \
        (ZoneNameLiteral), \
        __func__, \
        __FILE__, \
        static_cast<::plana::u32>(__LINE__), \
        (ColorHex) \
    )
#define PLANA_PROFILE_THREAD(ThreadNameLiteral) ::plana::core::Profiler::SetThreadName(ThreadNameLiteral)
#define PLANA_PROFILE_PLOT(PlotNameLiteral, ValueExpr) \
    ::plana::core::Profiler::PlotValue((PlotNameLiteral), static_cast<::plana::f64>(ValueExpr))

#else

#define PLANA_PROFILE_FRAME() ((void)0)
#define PLANA_PROFILE_SCOPE(ZoneNameLiteral) ((void)(ZoneNameLiteral))
#define PLANA_PROFILE_SCOPE_COLOR(ZoneNameLiteral, ColorHex) ((void)(ZoneNameLiteral), (void)(ColorHex))
#define PLANA_PROFILE_THREAD(ThreadNameLiteral) ((void)(ThreadNameLiteral))
#define PLANA_PROFILE_PLOT(PlotNameLiteral, ValueExpr) ((void)(PlotNameLiteral), (void)(ValueExpr))

#endif

}  // namespace plana::core
