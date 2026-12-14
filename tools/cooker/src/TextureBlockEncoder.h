#pragma once

#include <span>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// Encodes Width x Height RGBA8 texels (rows top to bottom) as 4x4 blocks in Target: BC7Srgb or BC7Unorm (all four
// channels), or BC5Unorm (red and green only, for a normal map's X and Y). Fails for any other Target.
[[nodiscard]] core::Result<std::vector<u8>> EncodeTextureBlocks(
    std::span<const u8> Rgba8,
    u32 Width,
    u32 Height,
    asset::CookedPixelFormat Target
);

}  // namespace plana::cooker
