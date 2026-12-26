// The one file that includes DirectXTex. Its SAL annotation macros (__valid, ...) break libstdc++ headers included
// after it, so every standard header comes first.

#include "TextureBlockEncoder.h"

// clang-format off
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <vector>

#include <bc7enc.h>

#include "plana/cooker/ParallelFor.h"

#include <DirectXTex.h>
// clang-format on

namespace plana::cooker {

namespace {

constexpr u32 BlockTexels = 4;
constexpr usize BlockRgba8Bytes = 64;
constexpr usize BlockBytes = 16;

// One row of blocks of an image; the last row and the last block may reach past its edge.
struct BlockRowJob {
    std::span<const u8> Rgba8;
    u32 Width = 0;
    u32 Height = 0;
    u32 BlockRow = 0;
    std::span<u8> OutBlocks;
};

void EncodeBc7Row(const BlockRowJob& Job) {
    static std::once_flag TablesBuilt;
    std::call_once(TablesBuilt, bc7enc_compress_block_init);
    bc7enc_compress_block_params Parameters{};
    bc7enc_compress_block_params_init(&Parameters);
    bc7enc_compress_block_params_init_linear_weights(&Parameters);
    // All 64 ways to split a block in two gain at most 0.6 dB over the 8 that fit most blocks, for twice the time.
    Parameters.m_max_partitions = 8;
    for (usize Block = 0; Block * BlockBytes < Job.OutBlocks.size(); ++Block) {
        // Texels past the edge repeat the last ones.
        std::array<u8, BlockRgba8Bytes> Texels{};
        for (u32 Texel = 0; Texel < BlockTexels * BlockTexels; ++Texel) {
            const u32 X = std::min(static_cast<u32>(Block) * BlockTexels + Texel % BlockTexels, Job.Width - 1u);
            const u32 Y = std::min(Job.BlockRow * BlockTexels + Texel / BlockTexels, Job.Height - 1u);
            const usize Source = (static_cast<usize>(Y) * Job.Width + X) * 4u;
            std::memcpy(Texels.data() + static_cast<usize>(Texel) * 4u, Job.Rgba8.data() + Source, 4u);
        }
        bc7enc_compress_block(Job.OutBlocks.data() + Block * BlockBytes, Texels.data(), &Parameters);
    }
}

[[nodiscard]] HRESULT EncodeBc5Row(const BlockRowJob& Job) {
    const usize RowBytes = static_cast<usize>(Job.Width) * 4u;
    const u32 FirstRow = Job.BlockRow * BlockTexels;
    const u32 RowCount = std::min(BlockTexels, Job.Height - FirstRow);
    const DirectX::Image Source{
        .width = Job.Width,
        .height = RowCount,
        .format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .rowPitch = RowBytes,
        .slicePitch = RowBytes * RowCount,
        .pixels = const_cast<u8*>(Job.Rgba8.data()) + RowBytes * FirstRow,
    };
    DirectX::ScratchImage Encoded;
    const HRESULT Status = DirectX::Compress(
        Source,
        DXGI_FORMAT_BC5_UNORM,
        DirectX::TEX_COMPRESS_DEFAULT,
        DirectX::TEX_THRESHOLD_DEFAULT,
        Encoded
    );
    if (SUCCEEDED(Status)) {
        std::memcpy(Job.OutBlocks.data(), Encoded.GetImage(0, 0, 0)->pixels, Job.OutBlocks.size());
    }
    return Status;
}

}  // namespace

core::Result<std::vector<u8>> EncodeTextureBlocks(
    std::span<const u8> Rgba8,
    u32 Width,
    u32 Height,
    asset::CookedPixelFormat Target
) {
    const bool IsBc7 = Target == asset::CookedPixelFormat::BC7Srgb || Target == asset::CookedPixelFormat::BC7Unorm;
    if (!IsBc7 && Target != asset::CookedPixelFormat::BC5Unorm) {
        return core::Fail(core::ErrorCode::Unsupported, "only BC5 and BC7 textures are block-encoded");
    }
    if (Width == 0 || Height == 0 || Rgba8.size() != static_cast<usize>(Width) * Height * 4u) {
        return core::Fail(core::ErrorCode::InvalidData, "the RGBA8 texels do not match the texture size");
    }

    const usize RowBytes = static_cast<usize>((Width + BlockTexels - 1u) / BlockTexels) * BlockBytes;
    const usize BlockRows = (Height + BlockTexels - 1u) / BlockTexels;
    std::vector<u8> Blocks(RowBytes * BlockRows);
    std::vector<HRESULT> Statuses(BlockRows, S_OK);
    ParallelFor(BlockRows, [&](usize Row) {
        const BlockRowJob Job{
            .Rgba8 = Rgba8,
            .Width = Width,
            .Height = Height,
            .BlockRow = static_cast<u32>(Row),
            .OutBlocks = std::span(Blocks).subspan(Row * RowBytes, RowBytes),
        };
        if (IsBc7) {
            EncodeBc7Row(Job);
        } else {
            Statuses[Row] = EncodeBc5Row(Job);
        }
    });
    for (const HRESULT Status : Statuses) {
        if (FAILED(Status)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("block encoding failed (HRESULT {:#010x})", static_cast<u32>(Status))
            );
        }
    }
    return Blocks;
}

}  // namespace plana::cooker
