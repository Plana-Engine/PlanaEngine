#pragma once

#include <atomic>
#include <chrono>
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

struct ProfileSourceLocation {
    const char* Name;
    const char* Function;
    const char* File;
    u32 Line;
    u32 Color;
};

class ProfileScopeGuard {
public:
    explicit ProfileScopeGuard(const ProfileSourceLocation& Location) noexcept;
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
        PLANA_PROFILE_CONCAT(ProfileLocation, __LINE__) \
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

// Crowd benchmark only (never merged): sums the wall time of each named scope.
class ScopeSum {
public:
    explicit ScopeSum(const char* InName) noexcept;
    void Add(u64 Ns) noexcept {
        TotalNs.fetch_add(Ns, std::memory_order_relaxed);
    }
    const char* Name = nullptr;
    std::atomic<u64> TotalNs{0};
    ScopeSum* Next = nullptr;
    static std::atomic<ScopeSum*> Head;
};
class ScopeSumGuard {
public:
    explicit ScopeSumGuard(ScopeSum& InSum) noexcept
        : Sum(&InSum)
        , Start(std::chrono::steady_clock::now()) {}
    ~ScopeSumGuard() {
        Sum->Add(
            static_cast<u64>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start).count()
            )
        );
    }
    ScopeSumGuard(const ScopeSumGuard&) = delete;
    ScopeSumGuard& operator=(const ScopeSumGuard&) = delete;

private:
    ScopeSum* Sum;
    std::chrono::steady_clock::time_point Start;
};
#define PLANA_SUM_CONCAT_INNER(A, B) A##B
#define PLANA_SUM_CONCAT(A, B) PLANA_SUM_CONCAT_INNER(A, B)

#define PLANA_PROFILE_FRAME() ((void)0)
#define PLANA_PROFILE_SCOPE(ZoneNameLiteral) \
    static ::plana::core::ScopeSum PLANA_SUM_CONCAT(ScopeSumOf, __LINE__){(ZoneNameLiteral)}; \
    const ::plana::core::ScopeSumGuard PLANA_SUM_CONCAT(ScopeSumGuardOf, __LINE__)( \
        PLANA_SUM_CONCAT(ScopeSumOf, __LINE__) \
    )
#define PLANA_PROFILE_SCOPE_TEXT(ZoneNameText) ((void)(ZoneNameText))
#define PLANA_PROFILE_SCOPE_COLOR(ZoneNameLiteral, ColorHex) ((void)(ZoneNameLiteral), (void)(ColorHex))
#define PLANA_PROFILE_THREAD(ThreadNameLiteral) ((void)(ThreadNameLiteral))
#define PLANA_PROFILE_PLOT(PlotNameLiteral, ValueExpression) ((void)(PlotNameLiteral), (void)(ValueExpression))

#endif

}  // namespace plana::core
