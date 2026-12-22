#pragma once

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
