#pragma once

#include <span>

#include "plana/cooker/TextureCooker.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// Where an upright face carries its features, as heights in the model.
struct FaceShadeLandmarks {
    f32 EyeHeightM = 0.0f;
    f32 NoseTipHeightM = 0.0f;
    f32 MouthHeightM = 0.0f;
    f32 ChinHeightM = 0.0f;
};

struct FaceShadeVertex {
    core::Vec3 PositionM{0.0f};
    core::Vec2 Uv{0.0f};
};

// The face shadow map (`face_sdf`) of a face whose UVs mirror about u = 0.5: how far round the light can go, from the
// front to the character's left, before each point falls into shade. The shade shapes an artist would draw for each
// light angle are stored for one average anime face and fitted to the landmarks. Every three vertices are a triangle.
[[nodiscard]] core::Result<DecodedImageRgba> DrawFaceShade(
    const FaceShadeLandmarks& Landmarks,
    std::span<const FaceShadeVertex> Triangles
);

}  // namespace plana::cooker
