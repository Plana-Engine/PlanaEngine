#include "plana/audio/SpatialMix.h"

#include <algorithm>
#include <cmath>

namespace plana::audio {

SpatialMix ComputeSpatialMix(const core::Vec3& ListenerRelative, const SpatialAttenuation& Attenuation) {
    const f32 DistanceM = glm::length(ListenerRelative);
    const f32 MinDistanceM = std::max(Attenuation.MinDistanceM, MinAttenuationDistanceM);
    const f32 MaxDistanceM = std::max(Attenuation.MaxDistanceM, MinDistanceM);
    SpatialMix Mix{};
    if (DistanceM >= MaxDistanceM) {
        Mix.Gain = 0.0f;
    } else if (DistanceM > MinDistanceM) {
        const f32 Fade = (MaxDistanceM - DistanceM) / (MaxDistanceM - MinDistanceM);
        Mix.Gain = (MinDistanceM / DistanceM) * Fade;
    }
    // Only the side-to-side part pans: a sound straight ahead, behind, above or below stays centered.
    if (DistanceM > 0.0f) {
        Mix.Pan = std::clamp(ListenerRelative.x / DistanceM, -1.0f, 1.0f);
    }
    return Mix;
}

f32 DecibelsToGain(f32 VolumeDb) {
    return std::pow(10.0f, VolumeDb / 20.0f);
}

}  // namespace plana::audio
