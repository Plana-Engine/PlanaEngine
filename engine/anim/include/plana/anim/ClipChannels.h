#pragma once

#include <optional>
#include <span>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/Types.h"

namespace plana::anim {

struct ClipKeySegment {
    u32 Frame0 = 0;
    u32 Frame1 = 0;
    f32 Alpha = 0.0f;
};

[[nodiscard]] ClipKeySegment FindClipKeySegment(
    std::span<const f32> Times,
    f32 Time,
    asset::AnimationInterpolation Interpolation
) noexcept;

// The key times of a channel, or none when the clip does not hold all of its keys.
[[nodiscard]] std::optional<std::span<const f32>> FindChannelTimes(
    const asset::AnimationAssetData& Clip,
    const asset::AnimationChannelBinaryDescription& Channel,
    u32 ValuesPerKey
) noexcept;

[[nodiscard]] f32 ResolveClipTime(const asset::AnimationAssetData& Clip, f32 TimeSec, bool Looping) noexcept;

[[nodiscard]] std::optional<usize> FindClipChannel(
    const asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    std::string_view TargetName = {}
) noexcept;

[[nodiscard]] bool SampleClipChannel(
    const asset::AnimationAssetData& Clip,
    usize ChannelIndex,
    f32 TimeSec,
    std::span<f32> Out
) noexcept;

[[nodiscard]] u32 CountClipCutsCrossed(const asset::AnimationAssetData& Clip, f32 From, f32 To) noexcept;

}  // namespace plana::anim
