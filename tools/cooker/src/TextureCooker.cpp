#include "plana/cooker/TextureCooker.h"

#include <stb_image.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>

#include "CookerFiles.h"
#include "TextureBlockEncoder.h"
#include "plana/cooker/IesProfile.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

f32 SrgbByteToLinear(u8 Value) noexcept {
    const f32 Normalized = static_cast<f32>(Value) / 255.0f;
    if (Normalized <= 0.04045f) {
        return Normalized / 12.92f;
    }
    return std::pow((Normalized + 0.055f) / 1.055f, 2.4f);
}

u8 LinearToSrgbByte(f32 Value) noexcept {
    const f32 Clamped = std::clamp(Value, 0.0f, 1.0f);
    const f32 Encoded =
        (Clamped <= 0.0031308f) ? (Clamped * 12.92f) : (1.055f * std::pow(Clamped, 1.0f / 2.4f) - 0.055f);
    return static_cast<u8>(std::lround(std::clamp(Encoded, 0.0f, 1.0f) * 255.0f));
}

u8 LinearToUnormByte(f32 Value) noexcept {
    const f32 Clamped = std::clamp(Value, 0.0f, 1.0f);
    return static_cast<u8>(std::lround(Clamped * 255.0f));
}

u16 Float32ToFloat16(f32 Value) noexcept {
    if (std::isnan(Value)) {
        return 0u;
    }
    const u32 Bits = std::bit_cast<u32>(Value);
    const u32 Sign = (Bits >> 16u) & 0x8000u;
    const i32 Exponent = static_cast<i32>((Bits >> 23u) & 0xFFu) - 127 + 15;
    u32 Mantissa = Bits & 0x007FFFFFu;

    if (Exponent <= 0) {
        if (Exponent < -10) {
            return static_cast<u16>(Sign);
        }
        Mantissa = (Mantissa | 0x00800000u) >> static_cast<u32>(1 - Exponent);
        return static_cast<u16>(Sign | (Mantissa >> 13u));
    }
    if (Exponent >= 31) {
        return static_cast<u16>(Sign | 0x7BFFu);
    }
    return static_cast<u16>(Sign | (static_cast<u32>(Exponent) << 10u) | (Mantissa >> 13u));
}

u32 ComputeMipChainCount(u32 Width, u32 Height) noexcept {
    u32 MaxDimension = std::max(Width, Height);
    u32 Count = 1;
    while (MaxDimension > 1u) {
        MaxDimension >>= 1u;
        ++Count;
    }
    return Count;
}

core::Vec4 SampleNearestRgba8(
    const DecodedImageRgba& Image,
    u32 TargetX,
    u32 TargetY,
    u32 DestinationW,
    u32 DestinationH
) noexcept {
    if (Image.Width == 0 || Image.Height == 0 || Image.PixelsRgba8.empty()) {
        return core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    }
    const u32 SourceX = static_cast<u32>(
        std::min<u64>(Image.Width - 1u, (static_cast<u64>(TargetX) * Image.Width) / std::max(1u, DestinationW))
    );
    const u32 SourceY = static_cast<u32>(
        std::min<u64>(Image.Height - 1u, (static_cast<u64>(TargetY) * Image.Height) / std::max(1u, DestinationH))
    );
    const usize Offset = (static_cast<usize>(SourceY) * Image.Width + SourceX) * 4u;
    return core::Vec4{
        static_cast<f32>(Image.PixelsRgba8[Offset + 0]) / 255.0f,
        static_cast<f32>(Image.PixelsRgba8[Offset + 1]) / 255.0f,
        static_cast<f32>(Image.PixelsRgba8[Offset + 2]) / 255.0f,
        static_cast<f32>(Image.PixelsRgba8[Offset + 3]) / 255.0f,
    };
}

std::vector<u8> DownsampleRgba8Mip(
    std::span<const u8> PreviousPixels,
    u32 PreviousW,
    u32 PreviousH,
    u32 NextW,
    u32 NextH,
    bool IsSrgb,
    bool IsNormalMap
) {
    std::vector<u8> OutPixels(static_cast<usize>(NextW) * static_cast<usize>(NextH) * 4u, 0u);

    auto FetchTexel = [&](u32 CoordinateX, u32 CoordinateY) -> core::Vec4 {
        const u32 ClampedX = std::min(CoordinateX, PreviousW - 1u);
        const u32 ClampedY = std::min(CoordinateY, PreviousH - 1u);
        const usize Off = (static_cast<usize>(ClampedY) * PreviousW + ClampedX) * 4u;
        if (IsSrgb) {
            return core::Vec4{
                SrgbByteToLinear(PreviousPixels[Off + 0]),
                SrgbByteToLinear(PreviousPixels[Off + 1]),
                SrgbByteToLinear(PreviousPixels[Off + 2]),
                static_cast<f32>(PreviousPixels[Off + 3]) / 255.0f,
            };
        }
        return core::Vec4{
            static_cast<f32>(PreviousPixels[Off + 0]) / 255.0f,
            static_cast<f32>(PreviousPixels[Off + 1]) / 255.0f,
            static_cast<f32>(PreviousPixels[Off + 2]) / 255.0f,
            static_cast<f32>(PreviousPixels[Off + 3]) / 255.0f,
        };
    };

    for (u32 DestinationY = 0; DestinationY < NextH; ++DestinationY) {
        const f32 Y0 = (static_cast<f32>(DestinationY) * static_cast<f32>(PreviousH)) / static_cast<f32>(NextH);
        const f32 Y1 = (static_cast<f32>(DestinationY + 1u) * static_cast<f32>(PreviousH)) / static_cast<f32>(NextH);
        const u32 FirstY = static_cast<u32>(std::floor(Y0));
        const u32 LastY = std::min(PreviousH, static_cast<u32>(std::ceil(Y1)));

        for (u32 DestinationX = 0; DestinationX < NextW; ++DestinationX) {
            const f32 X0 = (static_cast<f32>(DestinationX) * static_cast<f32>(PreviousW)) / static_cast<f32>(NextW);
            const f32 X1 =
                (static_cast<f32>(DestinationX + 1u) * static_cast<f32>(PreviousW)) / static_cast<f32>(NextW);
            const u32 FirstX = static_cast<u32>(std::floor(X0));
            const u32 LastX = std::min(PreviousW, static_cast<u32>(std::ceil(X1)));

            core::Vec4 Accumulated{0.0f};
            f32 WeightSum = 0.0f;
            for (u32 SourceY = FirstY; SourceY < LastY; ++SourceY) {
                const f32 Wy = std::min(static_cast<f32>(SourceY + 1u), Y1) - std::max(static_cast<f32>(SourceY), Y0);
                if (Wy <= 0.0f) {
                    continue;
                }
                for (u32 SourceX = FirstX; SourceX < LastX; ++SourceX) {
                    const f32 Wx =
                        std::min(static_cast<f32>(SourceX + 1u), X1) - std::max(static_cast<f32>(SourceX), X0);
                    if (Wx <= 0.0f) {
                        continue;
                    }
                    const f32 Weight = Wx * Wy;
                    Accumulated += FetchTexel(SourceX, SourceY) * Weight;
                    WeightSum += Weight;
                }
            }

            core::Vec4 Average =
                (WeightSum > 0.0f) ? (Accumulated / WeightSum) : FetchTexel(DestinationX * 2u, DestinationY * 2u);

            if (IsNormalMap) {
                core::Vec3 NormalVector = core::Vec3{Average.x, Average.y, Average.z} * 2.0f - core::Vec3{1.0f};
                const f32 LengthSquared = glm::dot(NormalVector, NormalVector);
                if (LengthSquared > 1e-8f) {
                    NormalVector = NormalVector / std::sqrt(LengthSquared);
                } else {
                    NormalVector = core::FlatTangentSpaceNormal;
                }
                const core::Vec3 Packed = NormalVector * 0.5f + core::Vec3{0.5f};
                Average = core::Vec4{Packed.x, Packed.y, Packed.z, Average.w};
            }

            const usize DestinationOffset = (static_cast<usize>(DestinationY) * NextW + DestinationX) * 4u;
            if (IsSrgb) {
                OutPixels[DestinationOffset + 0] = LinearToSrgbByte(Average.x);
                OutPixels[DestinationOffset + 1] = LinearToSrgbByte(Average.y);
                OutPixels[DestinationOffset + 2] = LinearToSrgbByte(Average.z);
                OutPixels[DestinationOffset + 3] = LinearToUnormByte(Average.w);
            } else {
                OutPixels[DestinationOffset + 0] = LinearToUnormByte(Average.x);
                OutPixels[DestinationOffset + 1] = LinearToUnormByte(Average.y);
                OutPixels[DestinationOffset + 2] = LinearToUnormByte(Average.z);
                OutPixels[DestinationOffset + 3] = LinearToUnormByte(Average.w);
            }
        }
    }

    return OutPixels;
}

std::vector<f32> DownsampleRgba32FMip(
    std::span<const f32> PreviousPixels,
    u32 PreviousW,
    u32 PreviousH,
    u32 NextW,
    u32 NextH
) {
    std::vector<f32> OutPixels(static_cast<usize>(NextW) * static_cast<usize>(NextH) * 4u, 0.0f);

    auto FetchTexel = [&](u32 CoordinateX, u32 CoordinateY) -> core::Vec4 {
        const u32 ClampedX = std::min(CoordinateX, PreviousW - 1u);
        const u32 ClampedY = std::min(CoordinateY, PreviousH - 1u);
        const usize Off = (static_cast<usize>(ClampedY) * PreviousW + ClampedX) * 4u;
        return core::Vec4{
            PreviousPixels[Off + 0],
            PreviousPixels[Off + 1],
            PreviousPixels[Off + 2],
            PreviousPixels[Off + 3]
        };
    };

    for (u32 DestinationY = 0; DestinationY < NextH; ++DestinationY) {
        const f32 Y0 = (static_cast<f32>(DestinationY) * static_cast<f32>(PreviousH)) / static_cast<f32>(NextH);
        const f32 Y1 = (static_cast<f32>(DestinationY + 1u) * static_cast<f32>(PreviousH)) / static_cast<f32>(NextH);
        const u32 FirstY = static_cast<u32>(std::floor(Y0));
        const u32 LastY = std::min(PreviousH, static_cast<u32>(std::ceil(Y1)));

        for (u32 DestinationX = 0; DestinationX < NextW; ++DestinationX) {
            const f32 X0 = (static_cast<f32>(DestinationX) * static_cast<f32>(PreviousW)) / static_cast<f32>(NextW);
            const f32 X1 =
                (static_cast<f32>(DestinationX + 1u) * static_cast<f32>(PreviousW)) / static_cast<f32>(NextW);
            const u32 FirstX = static_cast<u32>(std::floor(X0));
            const u32 LastX = std::min(PreviousW, static_cast<u32>(std::ceil(X1)));

            core::Vec4 Accumulated{0.0f};
            f32 WeightSum = 0.0f;
            for (u32 SourceY = FirstY; SourceY < LastY; ++SourceY) {
                const f32 Wy = std::min(static_cast<f32>(SourceY + 1u), Y1) - std::max(static_cast<f32>(SourceY), Y0);
                if (Wy <= 0.0f) {
                    continue;
                }
                for (u32 SourceX = FirstX; SourceX < LastX; ++SourceX) {
                    const f32 Wx =
                        std::min(static_cast<f32>(SourceX + 1u), X1) - std::max(static_cast<f32>(SourceX), X0);
                    if (Wx <= 0.0f) {
                        continue;
                    }
                    const f32 Weight = Wx * Wy;
                    Accumulated += FetchTexel(SourceX, SourceY) * Weight;
                    WeightSum += Weight;
                }
            }
            const core::Vec4 Average =
                (WeightSum > 0.0f) ? (Accumulated / WeightSum) : FetchTexel(DestinationX * 2u, DestinationY * 2u);
            const usize DestinationOffset = (static_cast<usize>(DestinationY) * NextW + DestinationX) * 4u;
            OutPixels[DestinationOffset + 0] = Average.x;
            OutPixels[DestinationOffset + 1] = Average.y;
            OutPixels[DestinationOffset + 2] = Average.z;
            OutPixels[DestinationOffset + 3] = Average.w;
        }
    }
    return OutPixels;
}

// The unit normals of a normal map as the material shows them, averaged down one mip at a time without normalizing, so
// that the length of each average says how much the bumps under it spread.
class AveragedNormals {
public:
    AveragedNormals(const OrmNormalMap& NormalMap, u32 InWidth, u32 InHeight)
        : Width(InWidth)
        , Height(InHeight) {
        const DecodedImageRgba& Image = NormalMap.Image;
        std::vector<f32> Normals(Image.PixelsRgba8.size(), 0.0f);
        for (usize Offset = 0; Offset < Normals.size(); Offset += 4u) {
            const core::Vec3 Bump =
                core::Vec3{Image.PixelsRgba8[Offset], Image.PixelsRgba8[Offset + 1], Image.PixelsRgba8[Offset + 2]} *
                    (2.0f / 255.0f) -
                core::Vec3{1.0f};
            const core::Vec3 Scaled{Bump.x * NormalMap.Scale, Bump.y * NormalMap.Scale, Bump.z};
            const f32 Length = glm::length(Scaled);
            const core::Vec3 Normal = Length > 1e-4f ? Scaled / Length : core::FlatTangentSpaceNormal;
            Normals[Offset + 0] = Normal.x;
            Normals[Offset + 1] = Normal.y;
            Normals[Offset + 2] = Normal.z;
        }
        Pixels = DownsampleRgba32FMip(Normals, Image.Width, Image.Height, Width, Height);
    }

    void HalveTo(u32 NextW, u32 NextH) {
        Pixels = DownsampleRgba32FMip(Pixels, Width, Height, NextW, NextH);
        Width = NextW;
        Height = NextH;
    }

    // Widens the roughness (G) of one ORM mip by the spread of the bumps it no longer shows: the averaged normal's
    // length r gives a von Mises-Fisher lobe of sharpness k = (3r - r^3) / (1 - r^2) (Neubelt and Pettineo 2013), and a
    // GGX lobe of width alpha has the sharpness 2 / alpha^2, so the two together have alpha^2 + 2 / k.
    void WidenRoughness(std::span<u8> OrmPixels, f32 RoughnessFactor) const {
        if (RoughnessFactor <= 0.0f) {
            return;
        }
        for (usize Offset = 0; Offset < OrmPixels.size(); Offset += 4u) {
            const f32 Length = std::clamp(
                glm::length(core::Vec3{Pixels[Offset], Pixels[Offset + 1], Pixels[Offset + 2]}),
                1e-3f,
                1.0f
            );
            const f32 Spread = 2.0f * (1.0f - Length * Length) / (3.0f * Length - Length * Length * Length);
            const f32 Roughness = static_cast<f32>(OrmPixels[Offset + 1]) / 255.0f * RoughnessFactor;
            const f32 Alpha = Roughness * Roughness;
            const f32 Widened = std::sqrt(std::sqrt(Alpha * Alpha + Spread));
            OrmPixels[Offset + 1] = LinearToUnormByte(Widened / RoughnessFactor);
        }
    }

private:
    u32 Width = 0;
    u32 Height = 0;
    std::vector<f32> Pixels;
};

std::vector<u8> ConvertFloat32ToRgba16FBytes(std::span<const f32> Rgba32F) {
    std::vector<u8> Bytes(Rgba32F.size() * sizeof(u16));
    auto* DestinationHalf = reinterpret_cast<u16*>(Bytes.data());
    for (usize Index = 0; Index < Rgba32F.size(); ++Index) {
        DestinationHalf[Index] = Float32ToFloat16(Rgba32F[Index]);
    }
    return Bytes;
}

struct StbiImageFree {
    void operator()(void* Pixels) const noexcept {
        stbi_image_free(Pixels);
    }
};

core::Result<CookedTexture> CookImageMips(
    const DecodedImageRgba& SourceImage,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    const std::optional<OrmNormalMap>& NormalMap,
    bool GenerateMipmaps,
    bool CompressBlocks
) {
    CookedTexture Result{};
    if (SourceImage.Width == 0 || SourceImage.Height == 0) {
        return core::Fail(core::ErrorCode::InvalidData, "Invalid zero-sized source image");
    }

    const bool CookHdr = SourceImage.IsHdrFloat || Semantic == TextureSemantic::HdrEnvironment;
    const bool IsSrgb =
        !CookHdr && (Semantic == TextureSemantic::BaseColorSrgb || Semantic == TextureSemantic::EmissiveSrgb);
    const bool IsNormal = (Semantic == TextureSemantic::NormalMapLinear);
    const u32 MipLevels = GenerateMipmaps ? ComputeMipChainCount(SourceImage.Width, SourceImage.Height) : 1u;

    Result.Header.Width = SourceImage.Width;
    Result.Header.Height = SourceImage.Height;
    Result.Header.ArrayLayers = 1;
    Result.Header.MipLevels = MipLevels;
    const bool Compress = CompressBlocks && !CookHdr;
    if (CookHdr) {
        Result.Header.PixelFormat = asset::CookedPixelFormat::RGBA16Float;
    } else if (Compress) {
        Result.Header.PixelFormat = IsNormal ? asset::CookedPixelFormat::BC5Unorm
            : IsSrgb                         ? asset::CookedPixelFormat::BC7Srgb
                                             : asset::CookedPixelFormat::BC7Unorm;
    } else {
        Result.Header.PixelFormat = IsSrgb ? asset::CookedPixelFormat::RGBA8Srgb : asset::CookedPixelFormat::RGBA8Unorm;
    }
    Result.Header.IsCubemap = 0;
    Result.Header.IsNormalMap = IsNormal ? 1u : 0u;
    Result.Header.IsSrgb = IsSrgb ? 1u : 0u;

    std::vector<std::vector<u8>> MipByteBuffers;
    MipByteBuffers.reserve(MipLevels);
    std::vector<std::pair<u32, u32>> MipDimensions;
    MipDimensions.reserve(MipLevels);

    if (CookHdr) {
        std::vector<f32> CurrentHdr = SourceImage.PixelsRgba32F;
        if (CurrentHdr.empty()) {
            CurrentHdr.resize(SourceImage.PixelsRgba8.size(), 1.0f);
            for (usize Index = 0; Index < SourceImage.PixelsRgba8.size(); ++Index) {
                CurrentHdr[Index] = SrgbByteToLinear(SourceImage.PixelsRgba8[Index]);
            }
        }

        u32 CurrentW = SourceImage.Width;
        u32 CurrentH = SourceImage.Height;
        for (u32 Mip = 0; Mip < MipLevels; ++Mip) {
            MipByteBuffers.push_back(ConvertFloat32ToRgba16FBytes(CurrentHdr));
            MipDimensions.emplace_back(CurrentW, CurrentH);
            if (Mip + 1u < MipLevels) {
                const u32 NextW = std::max(1u, CurrentW >> 1u);
                const u32 NextH = std::max(1u, CurrentH >> 1u);
                CurrentHdr = DownsampleRgba32FMip(CurrentHdr, CurrentW, CurrentH, NextW, NextH);
                CurrentW = NextW;
                CurrentH = NextH;
            }
        }
    } else {
        if (SourceImage.PixelsRgba8.size() !=
            static_cast<usize>(SourceImage.Width) * static_cast<usize>(SourceImage.Height) * 4u) {
            return core::Fail(core::ErrorCode::InvalidData, "RGBA8 buffer size mismatch");
        }

        std::vector<u8> CurrentRgba = SourceImage.PixelsRgba8;
        u32 CurrentW = SourceImage.Width;
        u32 CurrentH = SourceImage.Height;
        std::optional<AveragedNormals> Normals;
        if (NormalMap) {
            Normals.emplace(*NormalMap, CurrentW, CurrentH);
        }
        for (u32 Mip = 0; Mip < MipLevels; ++Mip) {
            std::vector<u8> MipPixels = CurrentRgba;
            if (Normals) {
                Normals->WidenRoughness(MipPixels, NormalMap->RoughnessFactor);
            }
            if (Compress) {
                core::Result<std::vector<u8>> Blocks =
                    EncodeTextureBlocks(MipPixels, CurrentW, CurrentH, Result.Header.PixelFormat);
                if (!Blocks) {
                    return core::Fail(Blocks.error());
                }
                MipByteBuffers.push_back(std::move(*Blocks));
            } else {
                MipByteBuffers.push_back(std::move(MipPixels));
            }
            MipDimensions.emplace_back(CurrentW, CurrentH);
            if (Mip + 1u < MipLevels) {
                const u32 NextW = std::max(1u, CurrentW >> 1u);
                const u32 NextH = std::max(1u, CurrentH >> 1u);
                CurrentRgba = DownsampleRgba8Mip(CurrentRgba, CurrentW, CurrentH, NextW, NextH, IsSrgb, IsNormal);
                if (Normals) {
                    Normals->HalveTo(NextW, NextH);
                }
                CurrentW = NextW;
                CurrentH = NextH;
            }
        }
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.reserve(1u + MipLevels);
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkTextureHeader,
            .Payload = core::BytesOf(Result.Header),
        }
    );

    for (u32 Mip = 0; Mip < MipLevels; ++Mip) {
        const auto [MipW, MipH] = MipDimensions[Mip];
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkTextureMip,
                .Param0 = (Mip & 0xFFFFu),
                .Param1 = (MipW & 0xFFFFu) | ((MipH & 0xFFFFu) << 16u),
                .Payload = MipByteBuffers[Mip],
            }
        );
    }

    const asset::AssetKind ContainerKind =
        (Semantic == TextureSemantic::HdrEnvironment) ? asset::AssetKind::Environment : asset::AssetKind::Texture;

    core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(ContainerKind, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext("texture container"));
    }
    Result.ContainerBytes = std::move(Container->Bytes);
    Result.ContentHash = Container->ContentHash;
    return Result;
}

}  // namespace

core::Result<DecodedImageRgba> DecodeImageBytes(std::span<const u8> EncodedBytes) {
    if (EncodedBytes.empty() || EncodedBytes.size() > static_cast<usize>(std::numeric_limits<i32>::max())) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "Encoded image byte buffer is empty or exceeds maximum supported size"
        );
    }

    const auto* RawPtr = EncodedBytes.data();
    const auto RawLength = static_cast<i32>(EncodedBytes.size());

    i32 Width = 0;
    i32 Height = 0;
    i32 Channels = 0;
    DecodedImageRgba OutImage{};

    if (stbi_is_hdr_from_memory(RawPtr, RawLength) != 0) {
        const std::unique_ptr<f32, StbiImageFree> Pixels{
            stbi_loadf_from_memory(RawPtr, RawLength, &Width, &Height, &Channels, 4)
        };
        if (Pixels == nullptr || Width <= 0 || Height <= 0) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                stbi_failure_reason() != nullptr ? stbi_failure_reason() : "stbi_loadf_from_memory failed"
            );
        }
        OutImage.Width = static_cast<u32>(Width);
        OutImage.Height = static_cast<u32>(Height);
        OutImage.IsHdrFloat = true;
        const usize FloatCount = static_cast<usize>(Width) * static_cast<usize>(Height) * 4u;
        OutImage.PixelsRgba32F.assign(Pixels.get(), Pixels.get() + FloatCount);
        return OutImage;
    }

    const std::unique_ptr<stbi_uc, StbiImageFree> Pixels{
        stbi_load_from_memory(RawPtr, RawLength, &Width, &Height, &Channels, 4)
    };
    if (Pixels == nullptr || Width <= 0 || Height <= 0) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            stbi_failure_reason() != nullptr ? stbi_failure_reason() : "stbi_load_from_memory failed"
        );
    }

    OutImage.Width = static_cast<u32>(Width);
    OutImage.Height = static_cast<u32>(Height);
    OutImage.IsHdrFloat = false;
    const usize ByteCount = static_cast<usize>(Width) * static_cast<usize>(Height) * 4u;
    OutImage.PixelsRgba8.assign(Pixels.get(), Pixels.get() + ByteCount);
    return OutImage;
}

core::Result<DecodedImageRgba> DecodeImageFile(std::string_view PhysicalFilePath) {
    std::ifstream Input(std::string(PhysicalFilePath), std::ios::binary | std::ios::ate);
    if (!Input.is_open()) {
        return core::Fail(core::ErrorCode::IoFailed, "Could not open image file: " + std::string(PhysicalFilePath));
    }
    const std::streamsize Size = Input.tellg();
    if (Size <= 0) {
        return core::Fail(core::ErrorCode::InvalidData, "Image file is empty: " + std::string(PhysicalFilePath));
    }
    std::vector<u8> Bytes(static_cast<usize>(Size));
    Input.seekg(0, std::ios::beg);
    if (!Input.read(reinterpret_cast<char*>(Bytes.data()), Size)) {
        return core::Fail(core::ErrorCode::IoFailed, "Failed reading image file: " + std::string(PhysicalFilePath));
    }
    return DecodeImageBytes(Bytes);
}

DecodedImageRgba CombineOrmImages(
    const DecodedImageRgba* OcclusionImage,
    const DecodedImageRgba* MetallicRoughnessImage
) {
    u32 Width = 1;
    u32 Height = 1;
    if (MetallicRoughnessImage != nullptr && MetallicRoughnessImage->Width > 0) {
        Width = std::max(Width, MetallicRoughnessImage->Width);
        Height = std::max(Height, MetallicRoughnessImage->Height);
    }
    if (OcclusionImage != nullptr && OcclusionImage->Width > 0) {
        Width = std::max(Width, OcclusionImage->Width);
        Height = std::max(Height, OcclusionImage->Height);
    }

    DecodedImageRgba Out{};
    Out.Width = Width;
    Out.Height = Height;
    Out.IsHdrFloat = false;
    Out.PixelsRgba8.resize(static_cast<usize>(Width) * static_cast<usize>(Height) * 4u, 255u);

    for (u32 PositionY = 0; PositionY < Height; ++PositionY) {
        for (u32 PositionX = 0; PositionX < Width; ++PositionX) {
            const f32 Occlusion = (OcclusionImage != nullptr && !OcclusionImage->PixelsRgba8.empty())
                ? SampleNearestRgba8(*OcclusionImage, PositionX, PositionY, Width, Height).x
                : 1.0f;
            const core::Vec4 MrSample =
                (MetallicRoughnessImage != nullptr && !MetallicRoughnessImage->PixelsRgba8.empty())
                ? SampleNearestRgba8(*MetallicRoughnessImage, PositionX, PositionY, Width, Height)
                : core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};

            const usize Off = (static_cast<usize>(PositionY) * Width + PositionX) * 4u;
            Out.PixelsRgba8[Off + 0] = LinearToUnormByte(Occlusion);
            Out.PixelsRgba8[Off + 1] = LinearToUnormByte(MrSample.y);  // G = Roughness
            Out.PixelsRgba8[Off + 2] = LinearToUnormByte(MrSample.z);  // B = Metallic
            Out.PixelsRgba8[Off + 3] = 255u;
        }
    }

    return Out;
}

core::Result<CookedTexture> CookDecodedTexture(
    const DecodedImageRgba& SourceImage,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps,
    bool CompressBlocks
) {
    return CookImageMips(SourceImage, Semantic, SourceHash, std::nullopt, GenerateMipmaps, CompressBlocks);
}

core::Result<CookedTexture> CookOrmTexture(
    const DecodedImageRgba& OrmImage,
    const std::optional<OrmNormalMap>& NormalMap,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps,
    bool CompressBlocks
) {
    return CookImageMips(OrmImage, TextureSemantic::LinearData, SourceHash, NormalMap, GenerateMipmaps, CompressBlocks);
}

core::Result<CookedTexture> CookTextureFromBytes(
    std::span<const u8> EncodedBytes,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps
) {
    const core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(EncodedBytes);
    if (!Decoded) {
        return core::Fail(Decoded.error());
    }
    return CookDecodedTexture(*Decoded, Semantic, SourceHash, GenerateMipmaps);
}

namespace {

core::Result<CookedTexture> CookImageSource(
    std::span<const u8> Source,
    std::string_view Extension,
    bool GenerateMipmaps,
    bool CompressBlocks
) {
    const core::Uuid SourceHash = asset::ComputeContentHash128(Source);
    if (ToLowerAscii(Extension) != ".ies") {
        const core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(Source);
        if (!Decoded) {
            return core::Fail(Decoded.error());
        }
        return CookDecodedTexture(
            *Decoded,
            TextureSemantic::BaseColorSrgb,
            SourceHash,
            GenerateMipmaps,
            CompressBlocks
        );
    }
    const std::string_view Text{reinterpret_cast<const char*>(Source.data()), Source.size()};
    const core::Result<IesProfile> Profile = ParseIesProfile(Text);
    if (!Profile) {
        return core::Fail(Profile.error());
    }
    return CookDecodedTexture(BakeIesProfileImage(*Profile), TextureSemantic::LinearData, SourceHash, false);
}

}  // namespace

bool IsImageSourceExtension(std::string_view Extension) {
    const std::string Lower = ToLowerAscii(Extension);
    return Lower == ".png" || Lower == ".jpg" || Lower == ".jpeg" || Lower == ".tga" || Lower == ".hdr" ||
        Lower == ".ies";
}

core::Result<ImageCookSummary> CookImageFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedDirectory,
    std::string_view LogicalKey,
    bool GenerateMipmaps,
    bool ForceRecook,
    bool CompressBlocks
) {
    ImageCookSummary Summary{};
    if (!LogicalKey.empty() && !HasContentRoot(LogicalKey)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(LogicalKey));
    }
    const std::filesystem::path InPath = Utf8ToPath(InputPhysicalPath);
    std::vector<u8> Source;
    {
        std::ifstream In(InPath, std::ios::binary);
        if (!In.is_open()) {
            return core::Fail(core::ErrorCode::IoFailed, "cannot open image: " + PathToUtf8(InPath));
        }
        Source.assign(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
    }
    const core::Result<CookedTexture> Cooked =
        CookImageSource(Source, PathToUtf8(InPath.extension()), GenerateMipmaps, CompressBlocks);
    if (!Cooked) {
        return core::Fail(Cooked.error().WithContext(PathToUtf8(InPath)));
    }
    Summary.LogicalKey =
        LogicalKey.empty() ? ("engine://textures/" + PathToUtf8(InPath.stem())) : std::string(LogicalKey);
    Summary.Width = Cooked->Header.Width;
    Summary.Height = Cooked->Header.Height;
    const core::Result<CookedFile> Written = WriteCookedAsset(
        Utf8ToPath(OutputCookedDirectory),
        Summary.LogicalKey,
        asset::AssetKind::Texture,
        Cooked->ContentHash,
        Cooked->ContainerBytes,
        ForceRecook
    );
    if (!Written) {
        return core::Fail(Written.error());
    }
    Summary.SkippedUpToDate = Written->SkippedUpToDate;
    Summary.CookedRelativePath = Written->CookedRelativePath;
    Summary.ManifestPath = Written->ManifestPath;
    return Summary;
}

}  // namespace plana::cooker
