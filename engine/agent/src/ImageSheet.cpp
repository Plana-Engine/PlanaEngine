#include "ImageSheet.h"

#include <algorithm>
#include <array>

namespace plana::agent {

render::ImageRgba8 MakeBlankSheet(u32 Width, u32 Height) {
    render::ImageRgba8 Sheet{.Width = Width, .Height = Height};
    Sheet.Pixels.resize(static_cast<usize>(Width) * Height * 4u);
    return Sheet;
}

void DrawSheetCell(
    const render::ImageRgba8& Source,
    const PixelRect& From,
    render::ImageRgba8& Sheet,
    const PixelRect& To
) {
    for (u32 Y = 0; Y < To.Height; ++Y) {
        const u32 FromY = From.Top + Y * From.Height / To.Height;
        const u32 ToY = std::max(FromY + 1u, From.Top + (Y + 1u) * From.Height / To.Height);
        for (u32 X = 0; X < To.Width; ++X) {
            const u32 FromX = From.Left + X * From.Width / To.Width;
            const u32 ToX = std::max(FromX + 1u, From.Left + (X + 1u) * From.Width / To.Width);
            std::array<u32, 4> Sum{};
            for (u32 SourceY = FromY; SourceY < ToY; ++SourceY) {
                for (u32 SourceX = FromX; SourceX < ToX; ++SourceX) {
                    const usize Pixel = (static_cast<usize>(SourceY) * Source.Width + SourceX) * 4u;
                    for (usize Channel = 0; Channel < 4u; ++Channel) {
                        Sum[Channel] += Source.Pixels[Pixel + Channel];
                    }
                }
            }
            const u32 Count = (ToY - FromY) * (ToX - FromX);
            const usize Pixel = (static_cast<usize>(To.Top + Y) * Sheet.Width + To.Left + X) * 4u;
            for (usize Channel = 0; Channel < 4u; ++Channel) {
                Sheet.Pixels[Pixel + Channel] = static_cast<u8>((Sum[Channel] + Count / 2u) / Count);
            }
        }
    }
}

}  // namespace plana::agent
