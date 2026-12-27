#pragma once

#include <span>

#include "plana/cooker/TexelPositions.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// The control map (`toon_control`) of hair, whose shade bias makes the middle of each lock fall into shade later than
// its sides, so that the edge of the shade splits into pointed locks. LockCount locks hang around the head. Every three
// vertices are a triangle.
[[nodiscard]] core::Result<DecodedImageRgba> DrawHairShade(u32 LockCount, std::span<const UvVertex> Triangles);

}  // namespace plana::cooker
