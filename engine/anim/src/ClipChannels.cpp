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
    ClipKeySegment Segment{};
    if (Times.size() <= 1u || Time <= Times.front()) {
        return Segment;
    }
    const auto Last = static_cast<u32>(Times.size() - 1u);
    if (Time >= Times.back()) {
        Segment.Frame0 = Last;
        Segment.Frame1 = Last;
        return Segment;
    }
    const auto Upper = std::ranges::upper_bound(Times, Time);
    Segment.Frame1 = std::clamp(static_cast<u32>(std::distance(Times.begin(), Upper)), 1u, Last);
    Segment.Frame0 = Segment.Frame1 - 1u;
    const f32 Span = Times[Segment.Frame1] - Times[Segment.Frame0];
    if (Interpolation != asset::AnimationInterpolation::Step && std::isfinite(Span) && Span > 1e-6f) {
        Segment.Alpha = std::clamp((Time - Times[Segment.Frame0]) / Span, 0.0f, 1.0f);
    }
    return Segment;
}

std::optional<std::span<const f32>> FindChannelTimes(
    const asset::AnimationAssetData& Clip,
    const asset::AnimationChannelBinaryDescription& Channel,
    u32 ValuesPerKey
) noexcept {
    const u64 ValueCount = static_cast<u64>(Channel.SampleCount) * ValuesPerKey;
    if (ValueCount == 0u ||
        static_cast<u64>(Channel.FirstTimeIndex) + Channel.SampleCount > Clip.KeyframeTimes.size() ||
        static_cast<u64>(Channel.FirstValueIndex) + ValueCount > Clip.KeyframeValues.size()) {
        return std::nullopt;
    }
    return std::span<const f32>(Clip.KeyframeTimes).subspan(Channel.FirstTimeIndex, Channel.SampleCount);
}

f32 ResolveClipTime(const asset::AnimationAssetData& Clip, f32 TimeSec, bool Looping) noexcept {
    const f32 SafeTime = std::isfinite(TimeSec) ? TimeSec : 0.0f;
    f32 EvaluationTime = 0.0f;
    if (std::isfinite(Clip.DurationSec) && Clip.DurationSec > 1e-5f) {
        if (Looping) {
            EvaluationTime = std::fmod(SafeTime, Clip.DurationSec);
            if (EvaluationTime < 0.0f) {
                EvaluationTime += Clip.DurationSec;
            }
        } else {
            EvaluationTime = std::clamp(SafeTime, 0.0f, Clip.DurationSec);
        }
    }
    return std::isfinite(EvaluationTime) ? EvaluationTime : 0.0f;
}

std::optional<usize> FindClipChannel(
    const asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    std::string_view TargetName
) noexcept {
    for (usize Index = 0; Index < Clip.Channels.size(); ++Index) {
        const asset::AnimationChannelBinaryDescription& Channel = Clip.Channels[Index];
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
    f32 TimeSec,
    std::span<f32> Out
) noexcept {
    if (ChannelIndex >= Clip.Channels.size()) {
        return false;
    }
    const asset::AnimationChannelBinaryDescription& Channel = Clip.Channels[ChannelIndex];
    const u32 Stride = Channel.ValueArity;
    const std::optional<std::span<const f32>> Times = FindChannelTimes(Clip, Channel, Stride);
    if (!Times) {
        return false;
    }
    const f32 Time = std::isfinite(TimeSec) ? TimeSec : 0.0f;

    const ClipKeySegment Segment = FindClipKeySegment(*Times, Time, Channel.Interpolation);
    const usize Count = std::min<usize>(Stride, Out.size());
    const usize Base0 = Channel.FirstValueIndex + (static_cast<usize>(Segment.Frame0) * Stride);
    const usize Base1 = Channel.FirstValueIndex + (static_cast<usize>(Segment.Frame1) * Stride);
    for (usize Component = 0; Component < Count; ++Component) {
        const f32 V0 = Clip.KeyframeValues[Base0 + Component];
        const f32 V1 = Clip.KeyframeValues[Base1 + Component];
        Out[Component] = V0 + ((V1 - V0) * Segment.Alpha);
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
