#pragma once

#include <span>
#include <string>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::render {

// File name of the Tony McMapface display-transform LUT, shipped next to the Slang shaders.
inline constexpr const char* TonyMcMapfaceLutFileName = "TonyMcMapface.dds";

// A cubic 3D LUT decoded to linear RGB floats, R fastest, then G, then B (index = (B * Size + G) * Size + R).
struct DecodedLut3D {
    u32 Size = 0;
    std::vector<f32> Rgb;
};

// Decodes an uncompressed DX10 DDS volume texture in R9G9B9E5_SHAREDEXP with equal width, height and depth
// (the format Tony McMapface ships in). Any other layout is an InvalidData error.
[[nodiscard]] core::Result<DecodedLut3D> DecodeRgb9e5DdsLut(std::span<const u8> Bytes);

// Lays a decoded LUT out as the unwrapped strip ToneMap.slang samples (Size slices of Size x Size along +X:
// X = B * Size + R, Y = G) in RGBA16F half floats.
[[nodiscard]] std::vector<u16> BuildLutStripRgba16F(const DecodedLut3D& Lut);

}  // namespace plana::render
