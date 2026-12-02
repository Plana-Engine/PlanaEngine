#pragma once

// M8 T1: reads the non-joint channels of a cooked clip (CameraOrbit, EntityField, MorphWeights, IkEnabled) for the
// timeline. Same segment rules as the pose sampler: clamped to the clip, linear unless the channel is Step, and at a
// cut (two samples at one time) the time itself reads the later sample.

#include <optional>
#include <span>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Index of the first channel with this property and target name (any name when TargetName is empty).
[[nodiscard]] std::optional<usize> FindClipChannel(
    const asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    std::string_view TargetName = {}
) noexcept;

// Writes min(ValueArity, Out.size()) values of channel ChannelIndex at TimeSeconds. False for a malformed channel.
bool SampleClipChannel(
    const asset::AnimationAssetData& Clip,
    usize ChannelIndex,
    f32 TimeSeconds,
    std::span<f32> Out
) noexcept;

// Number of cut times T with From < T <= To (forward playback crossing a cut).
[[nodiscard]] u32 CountClipCutsCrossed(const asset::AnimationAssetData& Clip, f32 From, f32 To) noexcept;

}  // namespace plana::anim
