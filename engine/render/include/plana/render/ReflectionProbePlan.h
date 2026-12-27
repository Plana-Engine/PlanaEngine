#pragma once

#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

inline constexpr u32 MaxReflectionProbes = 8u;
inline constexpr u32 ReflectionProbeFaceCount = 6u;

// The probes nearest to the camera, as many as there is room for, the smallest box first.
[[nodiscard]] std::vector<u32> OrderReflectionProbes(
    std::span<const RenderReflectionProbe> Probes,
    const core::WorldPosition64& CameraPosition
);

[[nodiscard]] std::vector<u32> AssignReflectionProbeSlots(
    std::span<const RenderReflectionProbe> Probes,
    std::span<const u32> Order,
    std::span<u64> SlotEntityIds
);

[[nodiscard]] u64 ComputeReflectionProbeCaptureKey(const RenderReflectionProbe& Probe, u64 ContentRevision) noexcept;

[[nodiscard]] core::Mat4 BuildCubeFaceView(u32 Face, const core::Vec3& Eye) noexcept;

}  // namespace plana::render
