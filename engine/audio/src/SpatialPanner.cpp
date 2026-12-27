#include "SpatialPanner.h"

#include <algorithm>

namespace plana::audio {

namespace {

// The value between Before[1] and Before[2], Blend of the way.
[[nodiscard]] f32 ReadCubic(const f32* Before, f32 Blend) {
    const f32 Slope = 0.5f * (Before[2] - Before[0]);
    const f32 Bend = Before[0] - (2.5f * Before[1]) + (2.0f * Before[2]) - (0.5f * Before[3]);
    const f32 Twist = (1.5f * (Before[1] - Before[2])) + (0.5f * (Before[3] - Before[0]));
    return Before[1] + (Blend * (Slope + (Blend * (Bend + (Blend * Twist)))));
}

}  // namespace

void SpatialPanner::SetDirection(const core::Vec3& InDirection) {
    if (InDirection == TargetDirection) {
        return;
    }
    TargetDirection = InDirection;
    BlocksToTarget = Heard ? SmoothingBlocks : 1u;
}

void SpatialPanner::SetHrtfFilters(const HeadphoneFilters* InFilters) {
    if (InFilters == Filters) {
        return;
    }
    Filters = InFilters;
    Headphones = HeadphoneState{};
    if (Filters != nullptr) {
        Headphones.Now = Filters->At(Direction);
        Headphones.Left.DelayFrames = Headphones.Now.Left.DelayFrames;
        Headphones.Right.DelayFrames = Headphones.Now.Right.DelayFrames;
    }
}

void SpatialPanner::Process(const f32* In, f32* Out, u32 FrameCount) {
    for (u32 Start = 0; Start < FrameCount; Start += BlockFrames) {
        const u32 Frames = std::min(BlockFrames, FrameCount - Start);
        const usize Sample = usize{Start} * 2u;
        f32 PanBefore = Direction.x;
        if (BlocksToTarget > 0u) {
            Direction += (TargetDirection - Direction) / static_cast<f32>(BlocksToTarget);
            --BlocksToTarget;
            if (Filters != nullptr) {
                Headphones.Now = Filters->At(Direction);
            }
        }
        if (!Heard) {
            PanBefore = Direction.x;
            Headphones.Left.DelayFrames = Headphones.Now.Left.DelayFrames;
            Headphones.Right.DelayFrames = Headphones.Now.Right.DelayFrames;
            Heard = true;
        }
        if (Filters != nullptr) {
            ProcessHeadphones(In + Sample, Out + Sample, Frames);
        } else {
            ProcessSpeakers(In + Sample, Out + Sample, Frames, PanBefore);
        }
    }
}

void SpatialPanner::ProcessSpeakers(const f32* In, f32* Out, u32 FrameCount, f32 PanBefore) const {
    const f32 PanStep = (Direction.x - PanBefore) / static_cast<f32>(FrameCount);
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        const f32 Pan = PanBefore + (PanStep * static_cast<f32>(Frame + 1u));
        const usize Sample = usize{Frame} * 2u;
        Out[Sample] = In[Sample] * std::clamp(1.0f - Pan, 0.0f, 1.0f);
        Out[Sample + 1u] = In[Sample + 1u] * std::clamp(1.0f + Pan, 0.0f, 1.0f);
    }
}

void SpatialPanner::ProcessHeadphones(const f32* In, f32* Out, u32 FrameCount) {
    auto& Mono = Headphones.Mono;
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        const usize Sample = usize{Frame} * 2u;
        Mono[MonoHistoryFrames + Frame] = 0.5f * (In[Sample] + In[Sample + 1u]);
    }
    const auto LeftOut = FilterForEar(Mono, Headphones.Now.Left, FrameCount, Headphones.Left);
    const auto RightOut = FilterForEar(Mono, Headphones.Now.Right, FrameCount, Headphones.Right);
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        const usize Sample = usize{Frame} * 2u;
        Out[Sample] = LeftOut[Frame];
        Out[Sample + 1u] = RightOut[Frame];
    }
    std::copy_n(Mono.begin() + FrameCount, MonoHistoryFrames, Mono.begin());
}

std::array<f32, SpatialPanner::BlockFrames> SpatialPanner::FilterForEar(
    const std::array<f32, MonoHistoryFrames + BlockFrames>& Mono,
    const EarFilter& Filter,
    u32 FrameCount,
    Ear& Side
) {
    const f32 DelayStep = (Filter.DelayFrames - Side.DelayFrames) / static_cast<f32>(FrameCount);
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        Side.DelayFrames += DelayStep;
        const f32 ReadAt = static_cast<f32>(MonoHistoryFrames - CubicReadFrames + Frame) - Side.DelayFrames;
        const auto Whole = static_cast<usize>(ReadAt);
        Side.Delayed[EarHistoryFrames + Frame] = ReadCubic(&Mono[Whole - 1u], ReadAt - static_cast<f32>(Whole));
    }
    Side.DelayFrames = Filter.DelayFrames;
    // Always whole blocks, one tap at a time: compilers turn this into SIMD without relaxed float rules.
    std::array<f32, BlockFrames> Heard{};
    for (usize Tap = 0; Tap < EarFilter::TapCount; ++Tap) {
        const f32* const Source = &Side.Delayed[EarHistoryFrames - Tap];
        for (usize Frame = 0; Frame < BlockFrames; ++Frame) {
            Heard[Frame] += Filter.Taps[Tap] * Source[Frame];
        }
    }
    std::copy_n(Side.Delayed.begin() + FrameCount, EarHistoryFrames, Side.Delayed.begin());
    return Heard;
}

}  // namespace plana::audio
