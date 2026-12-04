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

FramePacer::FramePacer(f64 InTickSeconds) noexcept
    : TickSeconds(InTickSeconds > 0.0 ? InTickSeconds : (1.0 / 60.0)) {}

void FramePacer::Reset() noexcept {
    AverageSeconds = 0.0;
    AveragedFrames = 0;
    OwedSeconds = 0.0;
    SmoothedOwedSeconds = 0.0;
}

f64 FramePacer::Advance(f64 MeasuredSeconds) noexcept {
    const f64 Measured = std::max(0.0, MeasuredSeconds);
    OwedSeconds += Measured;
    if (Measured > TickSeconds * HitchTicks || OwedSeconds > TickSeconds * (HitchTicks + 1.0)) {
        const f64 CatchUp = OwedSeconds;
        OwedSeconds = 0.0;
        SmoothedOwedSeconds = 0.0;
        return std::max(0.0, CatchUp);
    }
    // The first frames count equally, so the average is right after one burst instead of creeping up to it.
    AveragedFrames = std::min(AveragedFrames + 1u, 1000u);
    const f64 Weight = std::max(SmoothingWeight, 1.0 / static_cast<f64>(AveragedFrames));
    AverageSeconds += (Measured - AverageSeconds) * Weight;

    const f64 WholeTicks = std::round(AverageSeconds / TickSeconds);
    const f64 SnappedSeconds = WholeTicks * TickSeconds;
    const bool Snapped =
        WholeTicks >= 1.0 && std::abs(AverageSeconds - SnappedSeconds) <= SnappedSeconds * SnapTolerance;
    f64 Advanced = 0.0;
    if (Snapped) {
        Advanced = SnappedSeconds;
        if (SmoothedOwedSeconds > TickSeconds * CorrectionThreshold) {
            Advanced += TickSeconds;
            SmoothedOwedSeconds -= TickSeconds;
        } else if (SmoothedOwedSeconds < -TickSeconds * CorrectionThreshold) {
            Advanced -= TickSeconds;
            SmoothedOwedSeconds += TickSeconds;
        }
    } else {
        Advanced = std::max(0.0, AverageSeconds + SmoothedOwedSeconds * SmoothingWeight);
    }
    OwedSeconds -= Advanced;
    SmoothedOwedSeconds += (OwedSeconds - SmoothedOwedSeconds) * SmoothingWeight;
    return Advanced;
}

}  // namespace plana::core
