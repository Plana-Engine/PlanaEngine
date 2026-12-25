#include "plana/core/Profiler.h"

#if defined(PLANA_ENABLE_TRACY)
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wall"
#pragma clang diagnostic ignored "-Wextra"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#if !defined(TRACY_ENABLE)
#define TRACY_ENABLE 1
#endif
#include <tracy/TracyC.h>

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <cstddef>
#include <cstring>
#endif

namespace plana::core {

void Profiler::MarkFrameEnd([[maybe_unused]] const char* FrameName) noexcept {
#if defined(PLANA_ENABLE_TRACY)
    if (FrameName != nullptr) {
        TracyCFrameMarkNamed(FrameName);
    } else {
        TracyCFrameMark;
    }
#endif
}

void Profiler::SetThreadName([[maybe_unused]] const char* ThreadName) noexcept {
#if defined(PLANA_ENABLE_TRACY)
    if (ThreadName != nullptr) {
        TracyCSetThreadName(ThreadName);
    }
#endif
}

void Profiler::PlotValue([[maybe_unused]] const char* PlotName, [[maybe_unused]] f64 Value) noexcept {
#if defined(PLANA_ENABLE_TRACY)
    if (PlotName != nullptr) {
        TracyCPlot(PlotName, Value);
    }
#endif
}

#if defined(PLANA_ENABLE_TRACY)

static_assert(sizeof(ProfileSourceLocation) == sizeof(___tracy_source_location_data));
static_assert(alignof(ProfileSourceLocation) == alignof(___tracy_source_location_data));
static_assert(offsetof(ProfileSourceLocation, Name) == offsetof(___tracy_source_location_data, name));
static_assert(offsetof(ProfileSourceLocation, Function) == offsetof(___tracy_source_location_data, function));
static_assert(offsetof(ProfileSourceLocation, File) == offsetof(___tracy_source_location_data, file));
static_assert(offsetof(ProfileSourceLocation, Line) == offsetof(___tracy_source_location_data, line));
static_assert(offsetof(ProfileSourceLocation, Color) == offsetof(___tracy_source_location_data, color));

ProfileScopeGuard::ProfileScopeGuard(const ProfileSourceLocation& Location) noexcept {
    const auto* TracyLocation = reinterpret_cast<const ___tracy_source_location_data*>(&Location);
    const TracyCZoneCtx Zone = ___tracy_emit_zone_begin(TracyLocation, 1);
    Context.Id = Zone.id;
    Context.Active = Zone.active;
}

ProfileScopeGuard::ProfileScopeGuard(std::string_view Name, const char* Function, const char* File, u32 Line) noexcept {
    const u64 Location = ___tracy_alloc_srcloc_name(
        Line,
        File,
        std::strlen(File),
        Function,
        std::strlen(Function),
        Name.data(),
        Name.size(),
        0
    );
    const TracyCZoneCtx Zone = ___tracy_emit_zone_begin_alloc(Location, 1);
    Context.Id = Zone.id;
    Context.Active = Zone.active;
}

ProfileScopeGuard::~ProfileScopeGuard() noexcept {
    const TracyCZoneCtx Zone{.id = Context.Id, .active = Context.Active};
    ___tracy_emit_zone_end(Zone);
}

#endif

}  // namespace plana::core

#if !defined(PLANA_ENABLE_TRACY)
namespace plana::core {

std::atomic<ScopeSum*> ScopeSum::Head{nullptr};

ScopeSum::ScopeSum(const char* InName) noexcept
    : Name(InName) {
    Next = Head.load(std::memory_order_relaxed);
    while (!Head.compare_exchange_weak(Next, this, std::memory_order_release, std::memory_order_relaxed)) {
    }
}

}  // namespace plana::core
#endif
