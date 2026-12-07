#pragma once

// The sample clock World resource (World::SetResource). The runtime's `audio.update` system advances it once
// per fixed tick by the audio frames that tick covers (800 at 48 kHz and 60 Hz) and mixes exactly those frames,
// so the clock and the produced audio never drift apart. Timeline playback and game modules read time from here
// instead of accumulating their own float seconds.

#include <algorithm>
#include <cmath>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::world {

struct AudioClock {
    static constexpr std::string_view ResourceName = "AudioClock";

    // Frames mixed up to the end of the current tick.
    u64 Frames = 0;
    u32 SampleRate = 48000;
    // Fraction of a frame carried to the next tick when a tick's duration is not a whole number of frames
    // (simulation speed scaling, odd tick rates).
    f64 CarriedFraction = 0.0;

    [[nodiscard]] f64 GetSec() const noexcept {
        return (SampleRate > 0u) ? static_cast<f64>(Frames) / static_cast<f64>(SampleRate) : 0.0;
    }

    // Whole frames a tick of TickSec covers; updates CarriedFraction. Durations within a millionth of a frame
    // of a whole number count as that number, so 1/60 s at 48 kHz is always exactly 800.
    [[nodiscard]] u64 TakeTickFrames(f64 TickSec) noexcept {
        const f64 Exact = (std::max(TickSec, 0.0) * static_cast<f64>(SampleRate)) + CarriedFraction;
        const f64 Nearest = std::round(Exact);
        const f64 Whole = (std::abs(Exact - Nearest) < 1.0e-6) ? Nearest : std::floor(Exact);
        CarriedFraction = std::max(Exact - Whole, 0.0);
        return static_cast<u64>(Whole);
    }
};

}  // namespace plana::world
