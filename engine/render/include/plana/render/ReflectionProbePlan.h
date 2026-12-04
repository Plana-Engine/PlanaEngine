#pragma once

// Reflection probe bookkeeping the renderer does on the CPU each frame: which probes are used (smallest boxes first,
// at most MaxReflectionProbes), which persistent texture slot each one keeps across frames, and when a probe's
// captured cubemaps are out of date (capture key). Deterministic: ties keep the scene order.

#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

inline constexpr u32 MaxReflectionProbes = 8u;
// Capture faces in the Vulkan cube map layer order: +X, -X, +Y, -Y, +Z, -Z.
inline constexpr u32 ReflectionProbeFaceCount = 6u;

// Indices into Probes, smallest box volume first, at most MaxReflectionProbes. The shaders give a pixel to the first
// (smallest) boxes that contain it, so a room probe wins over a larger outdoor probe around it.
[[nodiscard]] std::vector<u32> OrderReflectionProbes(std::span<const RenderReflectionProbe> Probes);

// Gives each ordered probe a slot in SlotEntityIds (0 = free slot). A probe keeps the slot that already holds its
// entity; new probes take the free slots in order, and slots of probes that are gone are freed first. Returns the
// slot of each entry of Order.
[[nodiscard]] std::vector<u32> AssignReflectionProbeSlots(
    std::span<const RenderReflectionProbe> Probes,
    std::span<const u32> Order,
    std::span<u64> SlotEntityIds
);

// Changes whenever the probe's captured image would: its capture position, its recapture counter or the scene
// content revision (asset uploads, sky and light changes).
[[nodiscard]] u64 ComputeReflectionProbeCaptureKey(const RenderReflectionProbe& Probe, u64 ContentRevision) noexcept;

// Right-handed view matrix looking from Eye down cube face Face (same face order as ReflectionProbeFaceCount).
[[nodiscard]] core::Mat4 BuildReflectionProbeFaceView(u32 Face, const core::Vec3& Eye) noexcept;

}  // namespace plana::render
