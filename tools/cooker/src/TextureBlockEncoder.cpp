// The one file that includes DirectXTex (its SAL annotations need the standard headers first).

#include "TextureBlockEncoder.h"

#include <DirectXTex.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>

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

    const DirectX::Image Source{
        .width = Width,
        .height = Height,
        .format = SourceFormat,
        .rowPitch = RowBytes,
        .slicePitch = Rgba8.size(),
        // DirectXTex reads through a non-const pointer but does not write the source.
        .pixels = const_cast<u8*>(Rgba8.data()),
    };
    DirectX::ScratchImage Encoded;
    // BC7_QUICK tries only BC7 mode 6: about 20x faster than the full mode search, at slightly lower quality.
    const HRESULT Status = DirectX::Compress(
        Source,
        BlockFormat,
        DirectX::TEX_COMPRESS_PARALLEL | DirectX::TEX_COMPRESS_BC7_QUICK,
        DirectX::TEX_THRESHOLD_DEFAULT,
        Encoded
    );
    if (FAILED(Status) || Encoded.GetImageCount() != 1) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("block encoding failed (HRESULT {:#010x})", static_cast<u32>(Status))
        );
    }
    const DirectX::Image& Blocks = *Encoded.GetImage(0, 0, 0);
    return std::vector<u8>(Blocks.pixels, Blocks.pixels + Blocks.slicePitch);
}

}  // namespace plana::cooker
