#pragma once

#include <span>
#include <string>
#include <vector>

#include "plana/cooker/TextureCooker.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// The shadow on a face while the light stands at one angle, painted in the face's texture layout: white is lit, black
// is in shadow.
struct FaceShadowImage {
    // 0 lights the face from the front, 90 from the character's left, 180 from behind. The right side is mirrored.
    f32 LightAngleDeg = 0.0f;
    std::string Name;  // What errors call the image.
    DecodedImageRgba Image;
};

// Joins the images into the one map the toon face shading reads: its red channel holds the last light angle at which a
// texel is still lit, as (1 - cos(angle)) / 2. Between two images the edge of the shadow moves evenly from one to the
// other. The images must be the same size and in order of their angle, and a shadow may only grow with it.
[[nodiscard]] core::Result<DecodedImageRgba> BuildFaceShadowMap(std::span<const FaceShadowImage> Images);

}  // namespace plana::cooker
