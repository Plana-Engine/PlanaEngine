#include "plana/anim/ClipChannels.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace plana::anim {

ClipKeySegment FindClipKeySegment(
    std::span<const f32> Times,
    f32 Time,
    asset::AnimationInterpolation Interpolation
) noexcept {
    ClipKeySegment Seg{};
    if (Times.size() <= 1u || Time <= Times.front()) {
        return Seg;
    }
    const auto Last = static_cast<u32>(Times.size() - 1u);
    if (Time >= Times.back()) {
        Seg.Frame0 = Last;
        Seg.Frame1 = Last;
        return Seg;
    }
    const auto Upper = std::ranges::upper_bound(Times, Time);
    Seg.Frame1 = std::clamp(static_cast<u32>(std::distance(Times.begin(), Upper)), 1u, Last);
    Seg.Frame0 = Seg.Frame1 - 1u;
    const f32 Span = Times[Seg.Frame1] - Times[Seg.Frame0];
    if (Interpolation != asset::AnimationInterpolation::Step && std::isfinite(Span) && Span > 1e-6f) {
        Seg.Alpha = std::clamp((Time - Times[Seg.Frame0]) / Span, 0.0f, 1.0f);
    }
    return Seg;
}

f32 ResolveClipTime(const asset::AnimationAssetData& Clip, f32 TimeSeconds, bool Looping) noexcept {
    const f32 SafeTime = std::isfinite(TimeSeconds) ? TimeSeconds : 0.0f;
    f32 EvalTime = 0.0f;
    if (std::isfinite(Clip.DurationSeconds) && Clip.DurationSeconds > 1e-5f) {
        if (Looping) {
            EvalTime = std::fmod(SafeTime, Clip.DurationSeconds);
            if (EvalTime < 0.0f) {
                EvalTime += Clip.DurationSeconds;
            }
        } else {
            EvalTime = std::clamp(SafeTime, 0.0f, Clip.DurationSeconds);
        }
    }
    return std::isfinite(EvalTime) ? EvalTime : 0.0f;
}

std::optional<usize> FindClipChannel(
    const asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    std::string_view TargetName
) noexcept {
    for (usize Index = 0; Index < Clip.Channels.size(); ++Index) {
        const asset::AnimationChannelBinaryDesc& Channel = Clip.Channels[Index];
        if (Channel.TargetProperty != Property) {
            continue;
        }
        if (TargetName.empty()) {
            return Index;
        }
        if ((Channel.ChannelFlags & asset::AnimationChannelFlags::HasTargetName) != 0u &&
            Channel.TargetNameIndex < Clip.ChannelTargetNames.size() &&
            Clip.ChannelTargetNames[Channel.TargetNameIndex] == TargetName) {
            return Index;
        }
    }
    return std::nullopt;
}

bool SampleClipChannel(
    const asset::AnimationAssetData& Clip,
    usize ChannelIndex,
    f32 TimeSeconds,
    std::span<f32> Out
) noexcept {
    if (ChannelIndex >= Clip.Channels.size()) {
        return false;
    }
    const asset::AnimationChannelBinaryDesc& Channel = Clip.Channels[ChannelIndex];
    const u32 Stride = Channel.ValueArity;
    if (Channel.SampleCount == 0u || Stride == 0u ||
        static_cast<u64>(Channel.FirstTimeIndex) + Channel.SampleCount > Clip.KeyframeTimes.size() ||
        static_cast<u64>(Channel.FirstValueIndex) + (static_cast<u64>(Channel.SampleCount) * Stride) >
            Clip.KeyframeValues.size()) {
        return false;
    }
    const std::span<const f32> Times(Clip.KeyframeTimes.data() + Channel.FirstTimeIndex, Channel.SampleCount);
    const f32 Time = std::isfinite(TimeSeconds) ? TimeSeconds : 0.0f;

    const ClipKeySegment Seg = FindClipKeySegment(Times, Time, Channel.Interpolation);
    const usize Count = std::min<usize>(Stride, Out.size());
    const usize Base0 = Channel.FirstValueIndex + (static_cast<usize>(Seg.Frame0) * Stride);
    const usize Base1 = Channel.FirstValueIndex + (static_cast<usize>(Seg.Frame1) * Stride);
    for (usize Component = 0; Component < Count; ++Component) {
        const f32 V0 = Clip.KeyframeValues[Base0 + Component];
        const f32 V1 = Clip.KeyframeValues[Base1 + Component];
        Out[Component] = V0 + ((V1 - V0) * Seg.Alpha);
    }
    return true;
}

u32 CountClipCutsCrossed(const asset::AnimationAssetData& Clip, f32 From, f32 To) noexcept {
    u32 Count = 0;
    for (const f32 Cut : Clip.CutTimes) {
        if (Cut > From && Cut <= To) {
            ++Count;
        }
    }
    return Count;
}

}  // namespace plana::anim
