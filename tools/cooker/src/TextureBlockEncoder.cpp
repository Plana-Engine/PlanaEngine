// The one file that includes DirectXTex. Its SAL annotation macros (__valid, ...) break libstdc++ headers included
// after it, so every standard header comes first.

#include "TextureBlockEncoder.h"

// clang-format off
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <thread>

#include "plana/core/Thread.h"

#include <DirectXTex.h>
// clang-format on

namespace plana::cooker {

namespace {

struct BlockEncoding {
    DXGI_FORMAT Source = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT Blocks = DXGI_FORMAT_UNKNOWN;
};

[[nodiscard]] std::optional<BlockEncoding> FindBlockEncoding(asset::CookedPixelFormat Target) {
    if (Target == asset::CookedPixelFormat::BC7Srgb) {
        return BlockEncoding{.Source = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, .Blocks = DXGI_FORMAT_BC7_UNORM_SRGB};
    }
    if (Target == asset::CookedPixelFormat::BC7Unorm) {
        return BlockEncoding{.Source = DXGI_FORMAT_R8G8B8A8_UNORM, .Blocks = DXGI_FORMAT_BC7_UNORM};
    }
    if (Target == asset::CookedPixelFormat::BC5Unorm) {
        return BlockEncoding{.Source = DXGI_FORMAT_R8G8B8A8_UNORM, .Blocks = DXGI_FORMAT_BC5_UNORM};
    }
    return std::nullopt;
}

// Rows of whole blocks that one thread encodes.
struct Strip {
    std::vector<u8> Blocks;
    HRESULT Status = S_OK;
};

void EncodeStrip(std::span<const u8> Rgba8, u32 Width, const BlockEncoding& Encoding, Strip& Out) {
    const usize RowBytes = static_cast<usize>(Width) * 4u;
    const DirectX::Image Source{
        .width = Width,
        .height = Rgba8.size() / RowBytes,
        .format = Encoding.Source,
        .rowPitch = RowBytes,
        .slicePitch = Rgba8.size(),
        .pixels = const_cast<u8*>(Rgba8.data()),
    };
    DirectX::ScratchImage Encoded;
    Out.Status = DirectX::Compress(
        Source,
        Encoding.Blocks,
        DirectX::TEX_COMPRESS_BC7_QUICK,
        DirectX::TEX_THRESHOLD_DEFAULT,
        Encoded
    );
    if (SUCCEEDED(Out.Status)) {
        const DirectX::Image& Blocks = *Encoded.GetImage(0, 0, 0);
        Out.Blocks.assign(Blocks.pixels, Blocks.pixels + Blocks.slicePitch);
    }
}

}  // namespace

core::Result<std::vector<u8>> EncodeTextureBlocks(
    std::span<const u8> Rgba8,
    u32 Width,
    u32 Height,
    asset::CookedPixelFormat Target
) {
    const std::optional<BlockEncoding> Encoding = FindBlockEncoding(Target);
    if (!Encoding) {
        return core::Fail(core::ErrorCode::Unsupported, "only BC5 and BC7 textures are block-encoded");
    }
    const usize RowBytes = static_cast<usize>(Width) * 4u;
    if (Width == 0 || Height == 0 || Rgba8.size() != RowBytes * Height) {
        return core::Fail(core::ErrorCode::InvalidData, "the RGBA8 texels do not match the texture size");
    }

    // Horizontal strips of whole block rows encode on their own threads (DirectXTex's TEX_COMPRESS_PARALLEL needs an
    // OpenMP build of it, which vcpkg does not promise); BC blocks are stored row by row, so the strips concatenate.
    const u32 BlockRows = (Height + 3u) / 4u;
    const u32 ThreadCount = std::clamp(std::thread::hardware_concurrency(), 1u, BlockRows);
    const usize StripBytes = RowBytes * ((BlockRows + ThreadCount - 1u) / ThreadCount) * 4u;
    std::vector<Strip> Strips((Rgba8.size() + StripBytes - 1u) / StripBytes);
    {
        std::vector<std::jthread> Workers;
        Workers.reserve(Strips.size());
        for (Strip& Out : Strips) {
            const std::span<const u8> StripTexels = Rgba8.first(std::min(StripBytes, Rgba8.size()));
            Rgba8 = Rgba8.subspan(StripTexels.size());
            Workers.push_back(core::StartThread([StripTexels, Width, &Encoding, &Out] {
                EncodeStrip(StripTexels, Width, *Encoding, Out);
            }));
        }
    }
    std::vector<u8> Blocks;
    for (const Strip& Encoded : Strips) {
        if (FAILED(Encoded.Status)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("block encoding failed (HRESULT {:#010x})", static_cast<u32>(Encoded.Status))
            );
        }
        Blocks.insert(Blocks.end(), Encoded.Blocks.begin(), Encoded.Blocks.end());
    }
    return Blocks;
}

}  // namespace plana::cooker
