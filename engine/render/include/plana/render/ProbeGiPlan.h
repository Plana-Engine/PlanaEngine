#pragma once

// Realtime probe GI bookkeeping the renderer does on the CPU each frame: each volume's probe grid, which volumes are
// used, and which probes are re-traced this frame. Deterministic: ties keep the scene order.

#include <array>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

// The probe grid of one GI volume: ProbeCounts probes along each axis, ProbeSpacingM apart, from one corner of the box
// to the opposite one.
struct GiVolumeLayout {
    std::array<u32, 3> ProbeCounts{2u, 2u, 2u};
    core::Vec3 ProbeSpacingM{1.0f, 1.0f, 1.0f};

    [[nodiscard]] u32 GetProbeCount() const noexcept {
        return ProbeCounts[0] * ProbeCounts[1] * ProbeCounts[2];
    }
};

// About one probe every ProbeSpacingM along each axis of the box (spread evenly so the faces get probes too), at
// least 2 and at most interop::GiMaxProbesPerAxis per axis.
[[nodiscard]] GiVolumeLayout ComputeGiVolumeLayout(const core::Vec3& HalfExtentsM, f32 ProbeSpacingM) noexcept;

// Indices into Volumes, smallest box first (where volumes overlap, the room's own volume lights it rather than a
// larger one around it), at most interop::GiMaxVolumes; a volume that would pass interop::GiMaxProbes probes in total
// is left out.
[[nodiscard]] std::vector<u32> SelectGiVolumes(std::span<const RenderGiVolume> Volumes);

// The probes re-traced on one frame: ProbeCount probes from FirstProbe on, wrapping past the last probe to the first.
// Each frame continues where the one before stopped, so every probe is updated once every
// ceil(TotalProbes / ProbesPerFrame) frames.
struct GiProbeUpdateRange {
    u32 FirstProbe = 0;
    u32 ProbeCount = 0;
};

[[nodiscard]] GiProbeUpdateRange ScheduleGiProbeUpdates(u32 TotalProbes, u32 ProbesPerFrame, u64 FrameIndex) noexcept;

}  // namespace plana::render
