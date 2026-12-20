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

inline constexpr f32 MinGiCellSizeM = 0.01f;

struct GiVolumeLayout {
    std::array<u32, 3> ProbeCounts{2u, 2u, 2u};
    core::Vec3 ProbeSpacingM{1.0f, 1.0f, 1.0f};
    core::Vec3 FirstProbeOffsetM{-0.5f, -0.5f, -0.5f};

    [[nodiscard]] u32 GetProbeCount() const noexcept {
        return ProbeCounts[0] * ProbeCounts[1] * ProbeCounts[2];
    }
};

[[nodiscard]] GiVolumeLayout ComputeGiVolumeLayout(const core::Vec3& HalfExtentsM, f32 ProbeSpacingM) noexcept;

[[nodiscard]] std::vector<u32> SelectGiVolumes(std::span<const RenderGiVolume> Volumes);

struct GiProbeUpdateRange {
    u32 FirstProbe = 0;
    u32 ProbeCount = 0;
};

// The nearest ray count the trace pass can dispatch: whole groups of GiRayGroupSize, up to GiMaxRaysPerProbe.
[[nodiscard]] u32 RoundGiRaysPerProbe(u32 RaysPerProbe) noexcept;

[[nodiscard]] GiProbeUpdateRange ScheduleGiProbeUpdates(u32 TotalProbes, u32 ProbesPerFrame, u64 FrameIndex) noexcept;

}  // namespace plana::render
