#pragma once

// How loud a positional sound is and where it sits between the speakers, from where it is relative to the listener.
// The runtime turns each playing sound's position into the listener's axes (right +X, up +Y, forward -Z: AGENTS.md
// rule `axis-convention`) and hands the result to the mixer (AudioEngine::SetStreamMix), so the audio module never
// sees the World.

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::audio {

// The smallest MinDistanceM: a sound needs some size to have a full-volume core.
inline constexpr f32 MinAttenuationDistanceM = 0.01f;

// How a sound fades with distance: full volume up to MinDistanceM (at least MinAttenuationDistanceM), then inverse
// distance with a fade to silence at MaxDistanceM, so it never pops in or out at the edge.
struct SpatialAttenuation {
    f32 MinDistanceM = 1.0f;
    f32 MaxDistanceM = 30.0f;
};

struct SpatialMix {
    // Linear gain, 0 (silent) to 1.
    f32 Gain = 1.0f;
    // -1 = all left, 0 = centered, 1 = all right.
    f32 Pan = 0.0f;
};

// The mix of a sound at ListenerRelative (meters, in the listener's axes). A sound on the listener is centered.
[[nodiscard]] SpatialMix ComputeSpatialMix(const core::Vec3& ListenerRelative, const SpatialAttenuation& Attenuation);

// A volume in decibels (0 = unchanged, -6 = about half) as a linear gain.
[[nodiscard]] f32 DecibelsToGain(f32 VolumeDb);

}  // namespace plana::audio
