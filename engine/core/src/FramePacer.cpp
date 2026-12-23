#include "plana/core/FramePacer.h"

#include <algorithm>
#include <cmath>

namespace plana::core {

namespace {

constexpr f64 AverageWeight = 0.05;
constexpr f64 OwedTimeWeight = 0.05;
constexpr f64 SnapToleranceRatio = 0.1;
constexpr f64 CorrectionThresholdTicks = 0.75;
constexpr f64 HitchTicks = 4.0;

}  // namespace

FramePacer::FramePacer(f64 InTickSec) noexcept
    : TickSec(InTickSec > 0.0 ? InTickSec : DefaultFixedTickSec) {}

void FramePacer::Reset() noexcept {
    AverageSec = 0.0;
    AveragedFrames = 0;
    OwedSec = 0.0;
    SmoothedOwedSec = 0.0;
}

f64 FramePacer::Advance(f64 MeasuredSec) noexcept {
    const f64 Measured = std::max(0.0, MeasuredSec);
    OwedSec += Measured;
    if (Measured > TickSec * HitchTicks || OwedSec > TickSec * (HitchTicks + 1.0)) {
        const f64 CatchUp = OwedSec;
        OwedSec = 0.0;
        SmoothedOwedSec = 0.0;
        return std::max(0.0, CatchUp);
    }
    AveragedFrames = std::min(AveragedFrames + 1u, 1000u);
    const f64 Weight = std::max(AverageWeight, 1.0 / static_cast<f64>(AveragedFrames));
    AverageSec += (Measured - AverageSec) * Weight;

    const f64 WholeTicks = std::round(AverageSec / TickSec);
    const f64 SnappedSec = WholeTicks * TickSec;
    const bool Snapped = WholeTicks >= 1.0 && std::abs(AverageSec - SnappedSec) <= SnappedSec * SnapToleranceRatio;
    f64 Advanced = 0.0;
    if (Snapped) {
        Advanced = SnappedSec;
        if (SmoothedOwedSec > TickSec * CorrectionThresholdTicks) {
            Advanced += TickSec;
            SmoothedOwedSec -= TickSec;
        } else if (SmoothedOwedSec < -TickSec * CorrectionThresholdTicks) {
            Advanced -= TickSec;
            SmoothedOwedSec += TickSec;
        }
    } else {
        Advanced = std::max(0.0, AverageSec + SmoothedOwedSec * OwedTimeWeight);
    }
    OwedSec -= Advanced;
    SmoothedOwedSec += (OwedSec - SmoothedOwedSec) * OwedTimeWeight;
    return Advanced;
}

}  // namespace plana::core
