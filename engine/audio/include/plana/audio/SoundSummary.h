#pragma once

#include <span>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::audio {

// Levels are decibels relative to full scale: 0 is the loudest a sample can be, SilenceDb and below is silence.
inline constexpr f64 SilenceDb = -60.0;

struct SoundLevel {
    f64 StartSec = 0.0;
    f64 LoudnessDb = 0.0;
    // -1 is all left, 1 all right.
    f64 Balance = 0.0;
};

// What a stretch of stereo sound is like, in numbers, for someone who cannot listen to it.
struct SoundSummary {
    f64 PeakDb = 0.0;
    f64 LoudnessDb = 0.0;
    f64 Balance = 0.0;
    // Samples past full scale: they are cut off, which is heard as crackling.
    u64 ClippedSamples = 0;
    f64 SilentSec = 0.0;
    // How much of the energy lies below 250 Hz, between, and above 4 kHz; they add up to 1 unless all is silent.
    f64 LowShare = 0.0;
    f64 MiddleShare = 0.0;
    f64 HighShare = 0.0;
    std::vector<SoundLevel> Levels;

    [[nodiscard]] core::Json ToJson() const;
};

[[nodiscard]] SoundSummary SummarizeSound(std::span<const f32> StereoSamples, u32 SampleRate);

}  // namespace plana::audio
