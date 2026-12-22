#include "plana/runtime/FrameHistory.h"

#include <algorithm>
#include <cmath>

namespace plana::runtime {

void FrameSample::AddSystemTime(core::StringId System, f64 Ms) noexcept {
    if (!(Ms > SlowestSystems.back().Ms)) {
        return;
    }
    usize Slot = SlowestSystems.size() - 1;
    while (Slot > 0 && SlowestSystems[Slot - 1].Ms < Ms) {
        SlowestSystems[Slot] = SlowestSystems[Slot - 1];
        --Slot;
    }
    SlowestSystems[Slot] = FrameSystemTime{.System = System, .Ms = Ms};
}

void FrameHistory::Add(const FrameSample& Sample) {
    if (Samples.empty()) {
        Samples.resize(Capacity);
    }
    Samples[Next] = Sample;
    Next = (Next + 1) % Capacity;
    Count = std::min(Count + 1, Capacity);
}

void FrameHistory::Clear() noexcept {
    Next = 0;
    Count = 0;
}

const FrameSample& FrameHistory::Get(usize Index) const noexcept {
    const usize Oldest = (Next + Capacity - Count) % Capacity;
    return Samples[(Oldest + Index) % Capacity];
}

const FrameSample* FrameHistory::FindSlowest() const noexcept {
    const FrameSample* Slowest = nullptr;
    for (usize Index = 0; Index < Count; ++Index) {
        const FrameSample& Sample = Get(Index);
        if (Slowest == nullptr || Sample.WallMs > Slowest->WallMs) {
            Slowest = &Sample;
        }
    }
    return Slowest;
}

f64 FrameHistory::GetWallMsPercentile(f64 Fraction) const {
    if (Count == 0) {
        return 0.0;
    }
    std::vector<f64> WallMs;
    WallMs.reserve(Count);
    for (usize Index = 0; Index < Count; ++Index) {
        WallMs.push_back(Get(Index).WallMs);
    }
    const f64 Rank = std::ceil(std::clamp(Fraction, 0.0, 1.0) * static_cast<f64>(Count));
    const usize Nth = std::clamp<usize>(static_cast<usize>(Rank), 1, Count) - 1;
    std::nth_element(WallMs.begin(), WallMs.begin() + static_cast<std::ptrdiff_t>(Nth), WallMs.end());
    return WallMs[Nth];
}

}  // namespace plana::runtime
