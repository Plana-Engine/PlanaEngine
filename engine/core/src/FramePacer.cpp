#include "plana/core/FramePacer.h"

#include <algorithm>
#include <cmath>

namespace plana::core {

namespace {

// Weight of the newest frame: ~20 frames, long enough to average a vsync burst of a few refreshes.
constexpr f64 SmoothingWeight = 0.05;
// The display counts as refreshing at a whole number of ticks within this share of it (59.94 Hz, GPU frame jitter).
constexpr f64 SnapTolerance = 0.1;
// A whole tick is added or dropped when the smoothed difference to real time passes this share of a tick.
constexpr f64 CorrectionThreshold = 0.75;
// Beyond this many ticks the frame was a real hitch (load, dragged window): catch up at once.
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
    // The first frames count equally, so the average is right after one burst instead of creeping up to it.
    AveragedFrames = std::min(AveragedFrames + 1u, 1000u);
    const f64 Weight = std::max(SmoothingWeight, 1.0 / static_cast<f64>(AveragedFrames));
    AverageSec += (Measured - AverageSec) * Weight;

    const f64 WholeTicks = std::round(AverageSec / TickSec);
    const f64 SnappedSec = WholeTicks * TickSec;
    const bool Snapped = WholeTicks >= 1.0 && std::abs(AverageSec - SnappedSec) <= SnappedSec * SnapTolerance;
    f64 Advanced = 0.0;
    if (Snapped) {
        Advanced = SnappedSec;
        if (SmoothedOwedSec > TickSec * CorrectionThreshold) {
            Advanced += TickSec;
            SmoothedOwedSec -= TickSec;
        } else if (SmoothedOwedSec < -TickSec * CorrectionThreshold) {
            Advanced -= TickSec;
            SmoothedOwedSec += TickSec;
        }
    } else {
        Advanced = std::max(0.0, AverageSec + SmoothedOwedSec * SmoothingWeight);
    }
    OwedSec -= Advanced;
    SmoothedOwedSec += (OwedSec - SmoothedOwedSec) * SmoothingWeight;
    return Advanced;
}

}  // namespace plana::core
