#pragma once

// The last few seconds of frames, one sample each: wall time, ticks, per-stage CPU time and the slowest systems.
// The runtime adds a sample at the end of every timed frame; perf_inspect and DevTools read it to show frame time
// percentiles and to break a spike down into the stages and systems that made it.

#include <array>
#include <vector>

#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/SystemScheduler.h"

namespace plana::runtime {

struct FrameSystemTime {
    core::StringId System{};
    f64 Ms = 0.0;
};

struct FrameSample {
    static constexpr usize SlowestSystemCount = 5;

    u64 FrameIndex = 0;
    f64 WallMs = 0.0;
    u32 Ticks = 0;
    std::array<f64, world::StageCount<world::SystemStage>> StageMs{};
    // Slowest first; entries past the number of systems that ran stay empty.
    std::array<FrameSystemTime, SlowestSystemCount> SlowestSystems{};

    // Offers one system's time this frame: kept when it is among the slowest so far.
    void AddSystemTime(core::StringId System, f64 Ms) noexcept;
};

class FrameHistory {
public:
    static constexpr usize Capacity = 600;

    void Add(const FrameSample& Sample);
    void Clear() noexcept;

    [[nodiscard]] usize GetCount() const noexcept {
        return Count;
    }
    // Index 0 is the oldest kept sample.
    [[nodiscard]] const FrameSample& Get(usize Index) const noexcept;
    // nullptr when empty.
    [[nodiscard]] const FrameSample* FindSlowest() const noexcept;
    // Nearest-rank percentile of the kept wall times; Fraction is 0..1 (0.99 = p99). 0 when empty.
    [[nodiscard]] f64 GetWallMsPercentile(f64 Fraction) const;

private:
    std::vector<FrameSample> Samples;
    usize Next = 0;
    usize Count = 0;
};

}  // namespace plana::runtime
