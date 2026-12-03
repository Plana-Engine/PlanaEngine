#include "plana/anim/ClipChannels.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace plana::anim {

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

    u32 Frame0 = 0;
    u32 Frame1 = 0;
    f32 Alpha = 0.0f;
    if (Channel.SampleCount == 1u || Time <= Times.front()) {
        Frame0 = 0;
        Frame1 = 0;
    } else if (Time >= Times.back()) {
        Frame0 = Channel.SampleCount - 1u;
        Frame1 = Frame0;
    } else {
        const auto Upper = std::ranges::upper_bound(Times, Time);
        Frame1 = std::clamp(static_cast<u32>(std::distance(Times.begin(), Upper)), 1u, Channel.SampleCount - 1u);
        Frame0 = Frame1 - 1u;
        const f32 Span = Times[Frame1] - Times[Frame0];
        if (Channel.Interpolation != asset::AnimationInterpolation::Step && std::isfinite(Span) && Span > 1e-6f) {
            Alpha = std::clamp((Time - Times[Frame0]) / Span, 0.0f, 1.0f);
        }
    }
    const usize Count = std::min<usize>(Stride, Out.size());
    const usize Base0 = Channel.FirstValueIndex + (static_cast<usize>(Frame0) * Stride);
    const usize Base1 = Channel.FirstValueIndex + (static_cast<usize>(Frame1) * Stride);
    for (usize Component = 0; Component < Count; ++Component) {
        const f32 V0 = Clip.KeyframeValues[Base0 + Component];
        const f32 V1 = Clip.KeyframeValues[Base1 + Component];
        Out[Component] = V0 + ((V1 - V0) * Alpha);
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
