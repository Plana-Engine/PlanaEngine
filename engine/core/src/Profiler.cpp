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

void Profiler::PlotValueInt([[maybe_unused]] const char* PlotName, [[maybe_unused]] i64 Value) noexcept {
#if defined(PLANA_ENABLE_TRACY)
    if (PlotName != nullptr) {
        TracyCPlotI(PlotName, Value);
    }
#endif
}

void Profiler::EmitMessage([[maybe_unused]] std::string_view Text) noexcept {
#if defined(PLANA_ENABLE_TRACY)
    if (!Text.empty()) {
        TracyCMessage(Text.data(), Text.size());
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

ProfileScopeGuard::ProfileScopeGuard(const ProfileSourceLocation* Location) noexcept {
    // Layout-compatible static source location (see static_asserts above): Tracy registers the
    // pointer once, so entering a scope no longer allocates a dynamic source location.
    const auto* TracyLocation = reinterpret_cast<const ___tracy_source_location_data*>(Location);
    const TracyCZoneCtx Zone = ___tracy_emit_zone_begin(TracyLocation, 1);
    Context.Id = Zone.id;
    Context.Active = Zone.active;
}

ProfileScopeGuard::~ProfileScopeGuard() noexcept {
    const TracyCZoneCtx Zone{.id = Context.Id, .active = Context.Active};
    ___tracy_emit_zone_end(Zone);
}

void ProfileScopeGuard::SetDynamicText(std::string_view Text) noexcept {
    if (!Text.empty() && Context.Active != 0) {
        const TracyCZoneCtx Zone{.id = Context.Id, .active = Context.Active};
        ___tracy_emit_zone_text(Zone, Text.data(), Text.size());
    }
}

#endif

}  // namespace plana::core
