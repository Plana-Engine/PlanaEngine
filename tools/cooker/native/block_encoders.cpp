#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include <bc7enc.h>

#include <DirectXTex.h>

// Encodes RGBA8 rows to BC5. OutSize must be the size of the blocks. Returns an HRESULT.
extern "C" int32_t plana_encode_bc5(
    const uint8_t* Rgba8, size_t Width, size_t Rows, uint8_t* OutBlocks, size_t OutSize
) {
    const DirectX::Image Source{
        .width = Width,
        .height = Rows,
        .format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .rowPitch = Width * 4u,
        .slicePitch = Width * 4u * Rows,
        .pixels = const_cast<uint8_t*>(Rgba8),
    };
    DirectX::ScratchImage Encoded;
    const HRESULT Status = DirectX::Compress(
        Source, DXGI_FORMAT_BC5_UNORM, DirectX::TEX_COMPRESS_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, Encoded
    );
    if (SUCCEEDED(Status)) {
        if (Encoded.GetPixelsSize() != OutSize) {
            return E_FAIL;
        }
        std::memcpy(OutBlocks, Encoded.GetPixels(), OutSize);
    }
    return Status;
}

// Encodes blocks of 4x4 RGBA8 texels to BC7.
extern "C" void plana_encode_bc7(const uint8_t* Texels, size_t BlockCount, uint8_t* OutBlocks) {
    static std::once_flag TablesBuilt;
    std::call_once(TablesBuilt, bc7enc_compress_block_init);
    bc7enc_compress_block_params Parameters{};
    bc7enc_compress_block_params_init(&Parameters);
    bc7enc_compress_block_params_init_linear_weights(&Parameters);
    // All 64 ways to split a block in two gain at most 0.6 dB over the 8 that fit most blocks, for twice the time.
    Parameters.m_max_partitions = 8;
    for (size_t Block = 0; Block < BlockCount; ++Block) {
        bc7enc_compress_block(OutBlocks + Block * 16, Texels + Block * 64, &Parameters);
    }
}
