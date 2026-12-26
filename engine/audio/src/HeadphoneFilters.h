#pragma once

#include <array>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::audio {

// How the head changes a sound on its way to one ear.
struct EarFilter {
    static constexpr usize TapCount = 64;

    f32 DelayFrames = 0.0f;
    std::array<f32, TapCount> Taps{};
};

struct EarHrtfFilters {
    EarFilter Left;
    EarFilter Right;
};

// Head-related filters measured around a head: scripts/content/generate_headphone_filters.py makes the file.
class HeadphoneFilters {
public:
    static constexpr f32 MaxDelayFrames = 48.0f;

    [[nodiscard]] static core::Result<HeadphoneFilters> Parse(std::span<const u8> Bytes, u32 SampleRate);

    // Direction is in the listener's axes, 1 long. A shorter one is inside the head: the head changes the sound less,
    // and at zero not at all.
    [[nodiscard]] EarHrtfFilters At(const core::Vec3& Direction) const;

private:
    // AzimuthDeg turns left from the front, -180 to 180.
    [[nodiscard]] EarFilter LeftEarAt(f32 AzimuthDeg, f32 ElevationDeg) const;

    u32 ElevationCount = 0;
    u32 AzimuthCount = 0;
    // The left ear's: rows from straight down to straight up, columns around the head. The right ear mirrors them.
    std::vector<EarFilter> Filters;
};

}  // namespace plana::audio
