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

void Profiler::PlotValue([[maybe_unused]] const char* PlotName,
                         [[maybe_unused]] f64 Value) noexcept {
#if defined(PLANA_ENABLE_TRACY)
    if (PlotName != nullptr) {
        TracyCPlot(PlotName, Value);
    }
#endif
}

void Profiler::PlotValueInt([[maybe_unused]] const char* PlotName,
                            [[maybe_unused]] i64 Value) noexcept {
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

ProfileScopeGuard::ProfileScopeGuard(const char* ZoneName, const char* FunctionName,
                                     const char* FileName, u32 LineNumber, u32 ColorRgb) noexcept {
    const u64 SrcLoc = ___tracy_alloc_srcloc_name(
        LineNumber, FileName, FileName != nullptr ? std::strlen(FileName) : 0u, FunctionName,
        FunctionName != nullptr ? std::strlen(FunctionName) : 0u, ZoneName,
        ZoneName != nullptr ? std::strlen(ZoneName) : 0u, ColorRgb);
    const TracyCZoneCtx Zone = ___tracy_emit_zone_begin_alloc(SrcLoc, 1);
    Ctx.Id = Zone.id;
    Ctx.Active = Zone.active;
}

ProfileScopeGuard::~ProfileScopeGuard() noexcept {
    const TracyCZoneCtx Zone{.id = Ctx.Id, .active = Ctx.Active};
    ___tracy_emit_zone_end(Zone);
}

void ProfileScopeGuard::SetDynamicText(std::string_view Text) noexcept {
    if (!Text.empty() && Ctx.Active != 0) {
        const TracyCZoneCtx Zone{.id = Ctx.Id, .active = Ctx.Active};
        ___tracy_emit_zone_text(Zone, Text.data(), Text.size());
    }
}

#endif

}  // namespace plana::core
