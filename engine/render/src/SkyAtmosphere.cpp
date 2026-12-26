#include "plana/render/SkyAtmosphere.h"

#include <algorithm>
#include <cmath>

#include "RendererGpuTypes.h"

namespace plana::render {

namespace {

constexpr f32 LightDiscRadius = 0.00465f;

[[nodiscard]] core::Vec3 ExtinctionPerKm(f32 HeightKm, f32 HazeScale) noexcept {
    const f32 Haze = HazeScale * std::exp(-HeightKm / MieHeightKm);
    const f32 Ozone = std::max(0.0f, 1.0f - std::abs(HeightKm - OzoneCenterKm) / OzoneHalfWidthKm);
    return RayleighScatteringPerKm() * std::exp(-HeightKm / RayleighHeightKm) + core::Vec3{MieExtinctionPerKm * Haze} +
        OzoneAbsorptionPerKm() * Ozone;
}

}  // namespace

f32 RadiusKmAt(const RenderSkyAtmosphereSettings& Atmosphere, f64 WorldHeightM) noexcept {
    constexpr f32 LowestHeightKm = 0.002f;
    const f32 HeightKm = static_cast<f32>((WorldHeightM + static_cast<f64>(Atmosphere.GroundHeightM)) * 0.001);
    return GroundRadiusKm + std::clamp(HeightKm, LowestHeightKm, AtmosphereRadiusKm - GroundRadiusKm - 1.0f);
}

core::Vec3 LightThroughAtmosphere(f32 HazeScale, f32 RadiusKm, f32 CosLightZenith) noexcept {
    const f32 SinHorizon = std::min(GroundRadiusKm / RadiusKm, 1.0f);
    const f32 CosHorizon = -std::sqrt(1.0f - SinHorizon * SinHorizon);
    const f32 VisibleShare = glm::smoothstep(-LightDiscRadius, LightDiscRadius, CosLightZenith - CosHorizon);
    if (VisibleShare <= 0.0f) {
        return core::Vec3{0.0f};
    }
    const f32 Cos = std::max(CosLightZenith, CosHorizon);
    const f32 LengthKm = -RadiusKm * Cos +
        std::sqrt(std::max(RadiusKm * RadiusKm * (Cos * Cos - 1.0f) + AtmosphereRadiusKm * AtmosphereRadiusKm, 0.0f));
    constexpr u32 StepCount = 40;
    core::Vec3 Depth{0.0f};
    for (u32 Step = 0; Step < StepCount; ++Step) {
        const f32 T = (static_cast<f32>(Step) + 0.5f) / static_cast<f32>(StepCount) * LengthKm;
        const f32 Radius = std::sqrt(RadiusKm * RadiusKm + T * T + 2.0f * RadiusKm * Cos * T);
        Depth += ExtinctionPerKm(std::max(Radius - GroundRadiusKm, 0.0f), HazeScale);
    }
    return VisibleShare * glm::exp(-Depth * (LengthKm / static_cast<f32>(StepCount)));
}

}  // namespace plana::render
