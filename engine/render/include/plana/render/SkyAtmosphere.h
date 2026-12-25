#pragma once

#include "plana/core/Math.h"
#include "plana/render/RenderSettings.h"

namespace plana::render {

// The distance from the planet's center to a place in the world.
[[nodiscard]] f32 RadiusKmAt(const RenderSkyAtmosphereSettings& Atmosphere, f64 WorldHeightM) noexcept;

// The share of the sun's or the moon's light that reaches a place through the air. It fades to 0 while the disc sets.
[[nodiscard]] core::Vec3 LightThroughAtmosphere(f32 HazeScale, f32 RadiusKm, f32 CosLightZenith) noexcept;

}  // namespace plana::render
