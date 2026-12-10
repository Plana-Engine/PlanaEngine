#include "plana/render/ToneMapLut.h"

#include <cmath>
#include <cstring>
#include <format>

#include "plana/core/Math.h"

namespace plana::render {

namespace {

constexpr u32 DdsMagic = 0x20534444u;  // "DDS "
constexpr u32 Dx10FourCc = 0x30315844u;  // "DX10"
constexpr u32 DxgiRgb9e5 = 67u;  // DXGI_FORMAT_R9G9B9E5_SHAREDEXP
constexpr u32 DdsDimensionTexture3D = 4u;  // D3D10_RESOURCE_DIMENSION_TEXTURE3D
constexpr usize DdsHeaderBytes = 4 + 124;
constexpr usize Dx10HeaderBytes = 20;

u32 ReadU32(std::span<const u8> Bytes, usize Offset) {
    u32 Value = 0;
    std::memcpy(&Value, Bytes.data() + Offset, sizeof(Value));
    return Value;
}

}  // namespace

core::Result<DecodedLut3D> DecodeRgb9e5DdsLut(std::span<const u8> Bytes) {
    if (Bytes.size() < DdsHeaderBytes + Dx10HeaderBytes || ReadU32(Bytes, 0) != DdsMagic) {
        return core::Fail(core::ErrorCode::InvalidData, "not a DDS file");
    }
    const u32 Height = ReadU32(Bytes, 12);
    const u32 Width = ReadU32(Bytes, 16);
    const u32 Depth = ReadU32(Bytes, 24);
    const u32 FourCc = ReadU32(Bytes, 84);
    if (FourCc != Dx10FourCc) {
        return core::Fail(core::ErrorCode::InvalidData, "DDS has no DX10 header");
    }
    const u32 DxgiFormat = ReadU32(Bytes, DdsHeaderBytes);
    const u32 Dimension = ReadU32(Bytes, DdsHeaderBytes + 4);
    if (DxgiFormat != DxgiRgb9e5 || Dimension != DdsDimensionTexture3D) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("DDS must be a R9G9B9E5 3D texture (format {}, dimension {})", DxgiFormat, Dimension)
        );
    }
    if (Width < 2u || Width > 128u || Height != Width || Depth != Width) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("DDS LUT must be cubic with size 2..128 (got {}x{}x{})", Width, Height, Depth)
        );
    }
    const usize TexelCount = static_cast<usize>(Width) * Width * Width;
    const usize DataOffset = DdsHeaderBytes + Dx10HeaderBytes;
    if (Bytes.size() < DataOffset + TexelCount * 4u) {
        return core::Fail(core::ErrorCode::InvalidData, "DDS LUT data is truncated");
    }
    DecodedLut3D OutLut;
    OutLut.Size = Width;
    OutLut.Rgb.resize(TexelCount * 3u);
    for (usize Index = 0; Index < TexelCount; ++Index) {
        const u32 Packed = ReadU32(Bytes, DataOffset + Index * 4u);
        const i32 Exponent = static_cast<i32>(Packed >> 27u) - 15 - 9;
        const f32 Scale = std::ldexp(1.0f, Exponent);
        OutLut.Rgb[Index * 3u + 0u] = static_cast<f32>(Packed & 0x1FFu) * Scale;
        OutLut.Rgb[Index * 3u + 1u] = static_cast<f32>((Packed >> 9u) & 0x1FFu) * Scale;
        OutLut.Rgb[Index * 3u + 2u] = static_cast<f32>((Packed >> 18u) & 0x1FFu) * Scale;
    }
    return OutLut;
}

std::vector<u16> BuildLutStripRgba16F(const DecodedLut3D& Lut) {
    const usize Size = Lut.Size;
    std::vector<u16> Strip;
    if (Size < 2u || Lut.Rgb.size() != Size * Size * Size * 3u) {
        return Strip;
    }
    const usize StripWidth = Size * Size;
    Strip.resize(StripWidth * Size * 4u);
    const u16 One = static_cast<u16>(glm::packHalf1x16(1.0f));
    for (usize B = 0; B < Size; ++B) {
        for (usize G = 0; G < Size; ++G) {
            for (usize R = 0; R < Size; ++R) {
                const usize Source = ((B * Size + G) * Size + R) * 3u;
                const usize Destination = (G * StripWidth + B * Size + R) * 4u;
                for (usize C = 0; C < 3u; ++C) {
                    Strip[Destination + C] = static_cast<u16>(glm::packHalf1x16(Lut.Rgb[Source + C]));
                }
                Strip[Destination + 3u] = One;
            }
        }
    }
    return Strip;
}

}  // namespace plana::render
