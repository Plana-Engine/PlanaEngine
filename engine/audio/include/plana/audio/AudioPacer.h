#pragma once

// M8 A3: realtime pacing. With a sound card attached, the device clock (not the OS timer) decides how fast fixed
// ticks run: every tick mixes one tick of audio into the output ring, the device drains it at its own rate, and the
// ring level says whether ticks are running ahead (level above target: slow down) or behind (below: speed up). The
// runtime multiplies the measured frame time it feeds the fixed stepper by ComputeAudioPaceScale, so the tick
// clock follows the sound card within a fraction of a tick while frame timing stays smooth.

#include <algorithm>

#include "plana/core/Types.h"

namespace plana::audio {

struct AudioPacerConfig {
    // Ring level the pacer steers to: the latency between a tick mixing a sample and the card playing it.
    u32 TargetBufferedFrames = 2400;
    // Scale change per target-sized error (proportional gain).
    f64 Gain = 0.05;
    // Largest speed change in either direction (2% keeps pitch-free audio and frame pacing unnoticeable).
    f64 MaxAdjust = 0.02;
};

// Multiplier for the wall-clock seconds fed to the fixed stepper: 1 when the ring sits at the target level.
[[nodiscard]] inline f64 ComputeAudioPaceScale(u64 BufferedFrames, const AudioPacerConfig& Config = {}) noexcept {
    const f64 Target = static_cast<f64>(std::max(1u, Config.TargetBufferedFrames));
    const f64 Error = (Target - static_cast<f64>(BufferedFrames)) / Target;
    return 1.0 + std::clamp(Error * Config.Gain, -Config.MaxAdjust, Config.MaxAdjust);
}

}  // namespace plana::audio
