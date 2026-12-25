#pragma once

#include <algorithm>
#include <cmath>

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::audio {

inline constexpr u32 MinTargetBufferedFrames = core::AudioSampleRateHz / 20u;
inline constexpr f64 TargetBufferedTicks = 3.0;

[[nodiscard]] inline u32 ComputeTargetBufferedFrames(f64 TickSec) noexcept {
    const f64 TickFrames = std::max(0.0, TickSec) * static_cast<f64>(core::AudioSampleRateHz);
    constexpr f64 RoundingErrorFrames = 1.0e-6;
    const f64 WantedFrames = std::ceil((TargetBufferedTicks * TickFrames) - RoundingErrorFrames);
    return std::max(MinTargetBufferedFrames, static_cast<u32>(WantedFrames));
}

struct AudioPacerConfig {
    u32 TargetBufferedFrames = MinTargetBufferedFrames;
    f64 Gain = 0.05;
    f64 MaxAdjust = 0.02;
    u32 DeadZoneFrames = 0;
};

[[nodiscard]] inline f64 ComputeAudioPaceScale(u64 BufferedFrames, const AudioPacerConfig& Config = {}) noexcept {
    const f64 Target = static_cast<f64>(std::max(1u, Config.TargetBufferedFrames));
    const f64 Missing = Target - static_cast<f64>(BufferedFrames);
    const f64 DeadZone = static_cast<f64>(Config.DeadZoneFrames);
    const f64 Error = (Missing - std::clamp(Missing, -DeadZone, DeadZone)) / Target;
    return 1.0 + std::clamp(Error * Config.Gain, -Config.MaxAdjust, Config.MaxAdjust);
}

}  // namespace plana::audio
