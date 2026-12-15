#pragma once

#include <span>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

[[nodiscard]] core::Result<std::vector<u8>> EncodeTextureBlocks(
    std::span<const u8> Rgba8,
    u32 Width,
    u32 Height,
    asset::CookedPixelFormat Target
);

}  // namespace plana::cooker
