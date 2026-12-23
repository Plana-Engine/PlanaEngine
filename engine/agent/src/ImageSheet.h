#pragma once

#include "plana/core/Types.h"
#include "plana/render/GoldenImage.h"

namespace plana::agent {

struct PixelRect {
    u32 Left = 0;
    u32 Top = 0;
    u32 Width = 0;
    u32 Height = 0;
};

[[nodiscard]] render::ImageRgba8 MakeBlankSheet(u32 Width, u32 Height);

// One part of an image, averaged down into a cell of a sheet that shows several images side by side.
void DrawSheetCell(
    const render::ImageRgba8& Source,
    const PixelRect& From,
    render::ImageRgba8& Sheet,
    const PixelRect& To
);

}  // namespace plana::agent
