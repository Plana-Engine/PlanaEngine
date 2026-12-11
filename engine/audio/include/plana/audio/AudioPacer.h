#pragma once

// Realtime pacing. With a sound card attached, the device clock (not the OS timer) decides how fast fixed
// ticks run: every tick mixes one tick of audio into the output ring, the device drains it at its own rate, and the
// ring level says whether ticks are running ahead (level above target: slow down) or behind (below: speed up). The
// runtime multiplies the measured frame time it feeds the fixed stepper by ComputeAudioPaceScale, so the tick
// clock follows the sound card within a fraction of a tick while frame timing stays smooth.

#include <algorithm>
#include <cmath>

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::audio {

// Lowest ring level the pacer steers to: 50 ms.
inline constexpr u32 MinTargetBufferedFrames = core::AudioSampleRateHz / 20u;

// Ring level for ticks of TickSec: three ticks of audio, at least MinTargetBufferedFrames, so a vsynced window's
// one-tick dead zone (AudioPacerConfig::DeadZoneFrames) stays well inside it at slow tick rates.
[[nodiscard]] inline u32 ComputeTargetBufferedFrames(f64 TickSec) noexcept {
    const f64 TickFrames = std::max(0.0, TickSec) * static_cast<f64>(core::AudioSampleRateHz);
    // The slack keeps a whole number of frames that rounding left a hair above it (3 x 1/60 s = 2400) whole.
    return std::max(MinTargetBufferedFrames, static_cast<u32>(std::ceil((3.0 * TickFrames) - 1.0e-6)));
}

struct AudioPacerConfig {
    // Ring level the pacer steers to: the latency between a tick mixing a sample and the card playing it
    // (ComputeTargetBufferedFrames).
    u32 TargetBufferedFrames = MinTargetBufferedFrames;
    // Scale change per target-sized error (proportional gain).
    f64 Gain = 0.05;
    // Largest speed change in either direction (2% keeps pitch-free audio and frame pacing unnoticeable).
    f64 MaxAdjust = 0.02;
    // Ring errors up to this size leave the scale at 1. A vsynced window advances in whole ticks (core::FramePacer), so
    // the level can only sit within about one tick of the target; chasing the rest would add and drop ticks forever.
    u32 DeadZoneFrames = 0;
};

// Multiplier for the wall-clock seconds fed to the fixed stepper: 1 when the ring sits at the target level.
[[nodiscard]] inline f64 ComputeAudioPaceScale(u64 BufferedFrames, const AudioPacerConfig& Config = {}) noexcept {
    const f64 Target = static_cast<f64>(std::max(1u, Config.TargetBufferedFrames));
    const f64 Missing = Target - static_cast<f64>(BufferedFrames);
    const f64 DeadZone = static_cast<f64>(Config.DeadZoneFrames);
    const f64 Error = (Missing - std::clamp(Missing, -DeadZone, DeadZone)) / Target;
    return 1.0 + std::clamp(Error * Config.Gain, -Config.MaxAdjust, Config.MaxAdjust);
}

}  // namespace plana::audio
