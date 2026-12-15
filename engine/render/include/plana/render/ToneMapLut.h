#pragma once

#include <span>
#include <string>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::render {

// File name of the Tony McMapface display-transform LUT, shipped next to the Slang shaders.
inline constexpr const char* TonyMcMapfaceLutFileName = "TonyMcMapface.dds";

struct DecodedLut3D {
    u32 Size = 0;
    std::vector<f32> Rgb;
};

[[nodiscard]] core::Result<DecodedLut3D> DecodeRgb9e5DdsLut(std::span<const u8> Bytes);

[[nodiscard]] std::vector<u16> BuildLutStripRgba16F(const DecodedLut3D& Lut);

}  // namespace plana::render
