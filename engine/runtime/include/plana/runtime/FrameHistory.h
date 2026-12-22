#pragma once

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
    std::array<FrameSystemTime, SlowestSystemCount> SlowestSystems{};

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
    [[nodiscard]] const FrameSample& Get(usize Index) const noexcept;
    [[nodiscard]] const FrameSample* FindSlowest() const noexcept;
    [[nodiscard]] f64 GetWallMsPercentile(f64 Fraction) const;

private:
    std::vector<FrameSample> Samples;
    usize Next = 0;
    usize Count = 0;
};

}  // namespace plana::runtime
