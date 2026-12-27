#pragma once

#include <array>

#include "HeadphoneFilters.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::audio {

// How long the mixer takes to follow a changed volume or direction, so that a step between ticks does not click.
inline constexpr u32 MixSmoothingFrames = 480;

// Places one stereo stream around the listener: by left and right volume for speakers, by head-related filters for
// headphones.
class SpatialPanner {
public:
    // A unit vector in the listener's axes, or zero for a sound without a direction.
    void SetDirection(const core::Vec3& InDirection);
    // Null for speakers. The filters must outlive their use here.
    void SetHrtfFilters(const HeadphoneFilters* InFilters);

    void Process(const f32* In, f32* Out, u32 FrameCount);

private:
    static constexpr u32 BlockFrames = 32;
    static constexpr u32 SmoothingBlocks = MixSmoothingFrames / BlockFrames;
    // A cubic read between two frames also needs the one before and the one after them, so a sound is heard
    // CubicReadFrames later than its delay.
    static constexpr usize CubicReadFrames = 2;
    static constexpr usize MonoHistoryFrames =
        static_cast<usize>(HeadphoneFilters::MaxDelayFrames) + CubicReadFrames + 1u;
    static constexpr usize EarHistoryFrames = EarFilter::TapCount - 1u;

    struct Ear {
        f32 DelayFrames = 0.0f;
        std::array<f32, EarHistoryFrames + BlockFrames> Delayed{};
    };
    struct HeadphoneState {
        EarHrtfFilters Now{};
        std::array<f32, MonoHistoryFrames + BlockFrames> Mono{};
        Ear Left;
        Ear Right;
    };

    void ProcessSpeakers(const f32* In, f32* Out, u32 FrameCount, f32 PanBefore) const;
    void ProcessHeadphones(const f32* In, f32* Out, u32 FrameCount);
    [[nodiscard]] static std::array<f32, BlockFrames> FilterForEar(
        const std::array<f32, MonoHistoryFrames + BlockFrames>& Mono,
        const EarFilter& Filter,
        u32 FrameCount,
        Ear& Side
    );

    const HeadphoneFilters* Filters = nullptr;
    core::Vec3 Direction{0.0f};
    core::Vec3 TargetDirection{0.0f};
    u32 BlocksToTarget = 0;
    bool Heard = false;
    HeadphoneState Headphones;
};

}  // namespace plana::audio
