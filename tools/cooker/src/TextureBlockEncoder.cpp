// The one file that includes DirectXTex. Its SAL annotation macros (__valid, ...) break libstdc++ headers included
// after it, so every standard header comes first.

#include "TextureBlockEncoder.h"

// clang-format off
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <thread>

#include <DirectXTex.h>
// clang-format on

namespace plana::cooker {

core::Result<std::vector<u8>> EncodeTextureBlocks(
    std::span<const u8> Rgba8,
    u32 Width,
    u32 Height,
    asset::CookedPixelFormat Target
) {
    DXGI_FORMAT SourceFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    DXGI_FORMAT BlockFormat = DXGI_FORMAT_UNKNOWN;
    switch (Target) {
        case asset::CookedPixelFormat::BC7Srgb:
            // Both sides sRGB: the encoder keeps the stored values instead of converting them.
            SourceFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            BlockFormat = DXGI_FORMAT_BC7_UNORM_SRGB;
            break;
        case asset::CookedPixelFormat::BC7Unorm:
            BlockFormat = DXGI_FORMAT_BC7_UNORM;
            break;
        case asset::CookedPixelFormat::BC5Unorm:
            BlockFormat = DXGI_FORMAT_BC5_UNORM;
            break;
        case asset::CookedPixelFormat::Undefined:
        case asset::CookedPixelFormat::RGBA8Unorm:
        case asset::CookedPixelFormat::RGBA8Srgb:
        case asset::CookedPixelFormat::RG16Float:
        case asset::CookedPixelFormat::RGBA16Float:
        case asset::CookedPixelFormat::RGBA32Float:
            return core::Fail(core::ErrorCode::Unsupported, "only BC5 and BC7 textures are block-encoded");
    }
    const usize RowBytes = static_cast<usize>(Width) * 4u;
    if (Width == 0 || Height == 0 || Rgba8.size() != RowBytes * Height) {
        return core::Fail(core::ErrorCode::InvalidData, "the RGBA8 texels do not match the texture size");
    }

    // Horizontal strips of whole block rows encode on their own threads (DirectXTex's TEX_COMPRESS_PARALLEL needs an
    // OpenMP build of it, which vcpkg does not promise); BC blocks are stored row by row, so the strips concatenate.
    const u32 BlockRows = (Height + 3u) / 4u;
    const u32 StripCount = std::clamp(std::thread::hardware_concurrency(), 1u, BlockRows);
    const u32 BlockRowsPerStrip = (BlockRows + StripCount - 1u) / StripCount;
    std::vector<std::vector<u8>> Strips(StripCount);
    std::vector<HRESULT> Statuses(StripCount, S_OK);
    {
        std::vector<std::jthread> Workers;
        Workers.reserve(StripCount);
        for (u32 Strip = 0; Strip < StripCount; ++Strip) {
            const u32 FirstRow = std::min(Height, Strip * BlockRowsPerStrip * 4u);
            const u32 Rows = std::min(Height, FirstRow + BlockRowsPerStrip * 4u) - FirstRow;
            if (Rows == 0) {
                continue;
            }
            Workers.emplace_back([&, Strip, FirstRow, Rows] {
                const DirectX::Image Source{
                    .width = Width,
                    .height = Rows,
                    .format = SourceFormat,
                    .rowPitch = RowBytes,
                    .slicePitch = RowBytes * Rows,
                    // DirectXTex reads through a non-const pointer but does not write the source.
                    .pixels = const_cast<u8*>(Rgba8.data() + (RowBytes * FirstRow)),
                };
                DirectX::ScratchImage Encoded;
                // BC7_QUICK tries only BC7 mode 6: about 20x faster than the full mode search, slightly lower quality.
                Statuses[Strip] = DirectX::Compress(
                    Source,
                    BlockFormat,
                    DirectX::TEX_COMPRESS_BC7_QUICK,
                    DirectX::TEX_THRESHOLD_DEFAULT,
                    Encoded
                );
                if (SUCCEEDED(Statuses[Strip])) {
                    const DirectX::Image& Blocks = *Encoded.GetImage(0, 0, 0);
                    Strips[Strip].assign(Blocks.pixels, Blocks.pixels + Blocks.slicePitch);
                }
            });
        }
    }
    std::vector<u8> Blocks;
    for (u32 Strip = 0; Strip < StripCount; ++Strip) {
        if (FAILED(Statuses[Strip])) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("block encoding failed (HRESULT {:#010x})", static_cast<u32>(Statuses[Strip]))
            );
        }
        Blocks.insert(Blocks.end(), Strips[Strip].begin(), Strips[Strip].end());
    }
    return Blocks;
}

}  // namespace plana::cooker
