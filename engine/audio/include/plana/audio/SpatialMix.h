#pragma once

// How loud a positional sound is and where it sits between the speakers, from where it is relative to the listener.
// The runtime turns each playing sound's position into the listener's axes (right +X, up +Y, forward -Z: AGENTS.md
// rule `axis-convention`) and hands the result to the mixer (AudioEngine::SetStreamMix), so the audio module never
// sees the World.

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::audio {

inline constexpr f32 MinAttenuationDistanceM = 0.01f;

struct SpatialAttenuation {
    f32 MinDistanceM = 1.0f;
    f32 MaxDistanceM = 30.0f;
};

struct SpatialMix {
    f32 Gain = 1.0f;
    f32 Pan = 0.0f;
};

[[nodiscard]] SpatialMix ComputeSpatialMix(const core::Vec3& ListenerRelative, const SpatialAttenuation& Attenuation);

[[nodiscard]] f32 DecibelsToGain(f32 VolumeDb);

}  // namespace plana::audio
