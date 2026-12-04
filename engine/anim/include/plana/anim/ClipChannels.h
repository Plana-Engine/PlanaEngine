#pragma once

// Reads the non-joint channels of a cooked clip (CameraOrbit, EntityField, MorphWeights, IkEnabled) for the
// timeline. Same segment rules as the pose sampler: clamped to the clip, linear unless the channel is Step, and at a
// cut (two samples at one time) the time itself reads the later sample.

#include <optional>
#include <span>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/Types.h"

namespace plana::anim {

// The two keys around a time and the blend between them (Alpha 0: Frame0 only).
struct ClipKeySegment {
    u32 Frame0 = 0;
    u32 Frame1 = 0;
    f32 Alpha = 0.0f;
};

// Segment of one channel's sorted key times at Time: clamped to the first / last key, Alpha 0 for Step. Every clip
// sampler (pose, morph weights, timeline channels, MMD IK on / off) uses it, so they agree on cuts and ends.
[[nodiscard]] ClipKeySegment FindClipKeySegment(
    std::span<const f32> Times,
    f32 Time,
    asset::AnimationInterpolation Interpolation
) noexcept;

// Clip-local time: wrapped into [0, Duration) when Looping, else clamped to [0, Duration]. 0 for a non-finite time or a
// clip without a duration.
[[nodiscard]] f32 ResolveClipTime(const asset::AnimationAssetData& Clip, f32 TimeSeconds, bool Looping) noexcept;

// Index of the first channel with this property and target name (any name when TargetName is empty).
[[nodiscard]] std::optional<usize> FindClipChannel(
    const asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    std::string_view TargetName = {}
) noexcept;

// Writes min(ValueArity, Out.size()) values of channel ChannelIndex at TimeSeconds. False for a malformed channel.
[[nodiscard]] bool SampleClipChannel(
    const asset::AnimationAssetData& Clip,
    usize ChannelIndex,
    f32 TimeSeconds,
    std::span<f32> Out
) noexcept;

// Number of cut times T with From < T <= To (forward playback crossing a cut).
[[nodiscard]] u32 CountClipCutsCrossed(const asset::AnimationAssetData& Clip, f32 From, f32 To) noexcept;

}  // namespace plana::anim
