#pragma once

#include <cstddef>
#include <vector>

#include "plana/core/Types.h"

namespace plana::ui {

struct GlyphCoverage {
    const u8* Pixels = nullptr;
    std::ptrdiff_t RowStride = 0;
    u32 Width = 0;
    u32 Height = 0;
};

struct GlyphDistanceField {
    // 128 is the edge of the letter, 255 is SpreadPixels inside it, 0 is SpreadPixels outside.
    std::vector<u8> Pixels;
    u32 Width = 0;
    u32 Height = 0;
};

// Reaches SpreadPixels past the coverage on every side.
[[nodiscard]] GlyphDistanceField MakeGlyphDistanceField(const GlyphCoverage& Coverage, u32 SpreadPixels);

}  // namespace plana::ui
