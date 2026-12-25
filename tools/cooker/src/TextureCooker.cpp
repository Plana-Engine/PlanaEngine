#include "plana/cooker/TextureCooker.h"

#include <stb_image.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <thread>

#include "CookerFiles.h"
#include "TextureBlockEncoder.h"
#include "plana/cooker/CookSidecar.h"
#include "plana/cooker/IesProfile.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Math.h"
#include "plana/core/Thread.h"

namespace plana::cooker {

namespace {

f32 SrgbByteToLinear(u8 Value) noexcept {
    static const std::array<f32, 256> LinearValues = [] {
        std::array<f32, 256> Values{};
        for (usize Byte = 0; Byte < Values.size(); ++Byte) {
            const f32 Normalized = static_cast<f32>(Byte) / 255.0f;
            Values[Byte] =
                Normalized <= 0.04045f ? Normalized / 12.92f : std::pow((Normalized + 0.055f) / 1.055f, 2.4f);
        }
        return Values;
    }();
    return LinearValues[Value];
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

// The texels of the larger image under one texel of the smaller one, along one axis; the ends may be cut texels.
struct TexelSpan {
    u32 First = 0;
    u32 End = 0;
    f32 Begin = 0.0f;
    f32 Finish = 0.0f;

    [[nodiscard]] f32 CoveredPart(u32 Texel) const noexcept {
        return std::max(
            std::min(static_cast<f32>(Texel + 1u), Finish) - std::max(static_cast<f32>(Texel), Begin),
            0.0f
        );
    }
};

[[nodiscard]] TexelSpan SpanUnderTexel(u32 Texel, u32 SourceCount, u32 Count) noexcept {
    const f32 Begin = (static_cast<f32>(Texel) * static_cast<f32>(SourceCount)) / static_cast<f32>(Count);
    const f32 Finish = (static_cast<f32>(Texel + 1u) * static_cast<f32>(SourceCount)) / static_cast<f32>(Count);
    return TexelSpan{
        .First = static_cast<u32>(std::floor(Begin)),
        .End = std::min(SourceCount, static_cast<u32>(std::ceil(Finish))),
        .Begin = Begin,
        .Finish = Finish,
    };
}

struct ImageSize {
    u32 Width = 0;
    u32 Height = 0;
};

[[nodiscard]] constexpr ImageSize NextMipSize(ImageSize Size) noexcept {
    return ImageSize{.Width = std::max(1u, Size.Width / 2u), .Height = std::max(1u, Size.Height / 2u)};
}

// Writes the area average of the larger image for each texel of the next mip, bands of rows at once. Texel offsets
// count from the first component, four components a texel.
template <typename ReadTexelType, typename WriteTexelType>
void AverageIntoNextMip(ImageSize Source, ImageSize Next, ReadTexelType&& ReadTexel, WriteTexelType&& WriteTexel) {
    const auto AverageRow = [&](u32 Y) {
        const TexelSpan Rows = SpanUnderTexel(Y, Source.Height, Next.Height);
        for (u32 X = 0; X < Next.Width; ++X) {
            const TexelSpan Columns = SpanUnderTexel(X, Source.Width, Next.Width);
            core::Vec4 Sum{0.0f};
            f32 WeightSum = 0.0f;
            for (u32 SourceY = Rows.First; SourceY < Rows.End; ++SourceY) {
                for (u32 SourceX = Columns.First; SourceX < Columns.End; ++SourceX) {
                    const f32 Weight = Columns.CoveredPart(SourceX) * Rows.CoveredPart(SourceY);
                    Sum += ReadTexel((static_cast<usize>(SourceY) * Source.Width + SourceX) * 4u) * Weight;
                    WeightSum += Weight;
                }
            }
            WriteTexel((static_cast<usize>(Y) * Next.Width + X) * 4u, Sum / WeightSum);
        }
    };
    constexpr u32 RowsPerBand = 64;
    std::vector<std::jthread> Bands;
    for (u32 First = RowsPerBand; First < Next.Height; First += RowsPerBand) {
        const u32 End = std::min(First + RowsPerBand, Next.Height);
        Bands.push_back(core::StartThread([&AverageRow, First, End] {
            for (u32 Y = First; Y < End; ++Y) {
                AverageRow(Y);
            }
        }));
    }
    for (u32 Y = 0; Y < std::min(RowsPerBand, Next.Height); ++Y) {
        AverageRow(Y);
    }
}

// An average of unit normals is shorter than one.
[[nodiscard]] core::Vec4 RenormalizePackedNormal(const core::Vec4& Packed) noexcept {
    const core::Vec3 Normal = core::Vec3{Packed} * 2.0f - core::Vec3{1.0f};
    const f32 LengthSquared = glm::dot(Normal, Normal);
    const core::Vec3 Unit = LengthSquared > 1e-8f ? Normal / std::sqrt(LengthSquared) : core::FlatTangentSpaceNormal;
    return core::Vec4{Unit * 0.5f + core::Vec3{0.5f}, Packed.w};
}

[[nodiscard]] std::vector<u8> DownsampleRgba8Mip(
    std::span<const u8> SourcePixels,
    ImageSize Source,
    ImageSize Next,
    bool IsSrgb,
    bool IsNormalMap
) {
    std::vector<u8> Pixels(static_cast<usize>(Next.Width) * Next.Height * 4u);
    AverageIntoNextMip(
        Source,
        Next,
        [&](usize Texel) {
            const auto ReadColor = [&](usize Component) {
                const u8 Value = SourcePixels[Texel + Component];
                return IsSrgb ? SrgbByteToLinear(Value) : static_cast<f32>(Value) / 255.0f;
            };
            const f32 Alpha = static_cast<f32>(SourcePixels[Texel + 3]) / 255.0f;
            return core::Vec4{ReadColor(0), ReadColor(1), ReadColor(2), Alpha};
        },
        [&](usize Texel, const core::Vec4& Average) {
            const core::Vec4 Value = IsNormalMap ? RenormalizePackedNormal(Average) : Average;
            const auto ToColorByte = IsSrgb ? LinearToSrgbByte : LinearToUnormByte;
            Pixels[Texel + 0] = ToColorByte(Value.x);
            Pixels[Texel + 1] = ToColorByte(Value.y);
            Pixels[Texel + 2] = ToColorByte(Value.z);
            Pixels[Texel + 3] = LinearToUnormByte(Value.w);
        }
    );
    return Pixels;
}

[[nodiscard]] std::vector<f32> DownsampleRgba32FMip(
    std::span<const f32> SourcePixels,
    ImageSize Source,
    ImageSize Next
) {
    std::vector<f32> Pixels(static_cast<usize>(Next.Width) * Next.Height * 4u);
    AverageIntoNextMip(
        Source,
        Next,
        [&](usize Texel) {
            return core::Vec4{
                SourcePixels[Texel + 0],
                SourcePixels[Texel + 1],
                SourcePixels[Texel + 2],
                SourcePixels[Texel + 3]
            };
        },
        [&](usize Texel, const core::Vec4& Average) {
            Pixels[Texel + 0] = Average.x;
            Pixels[Texel + 1] = Average.y;
            Pixels[Texel + 2] = Average.z;
            Pixels[Texel + 3] = Average.w;
        }
    );
    return Pixels;
}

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

namespace {

struct EncodedMip {
    u32 Width = 0;
    u32 Height = 0;
    std::vector<u8> Bytes;
};

[[nodiscard]] asset::TextureHeaderBinaryDescription MakeTextureHeader(
    const DecodedImageRgba& Image,
    TextureSemantic Semantic,
    bool GenerateMipmaps,
    bool CompressBlocks
) {
    const bool IsHdr = Image.IsHdrFloat || Semantic == TextureSemantic::HdrEnvironment;
    const bool IsSrgb =
        !IsHdr && (Semantic == TextureSemantic::BaseColorSrgb || Semantic == TextureSemantic::EmissiveSrgb);
    const bool IsNormal = Semantic == TextureSemantic::NormalMapLinear;
    asset::TextureHeaderBinaryDescription Header{};
    Header.Width = Image.Width;
    Header.Height = Image.Height;
    Header.ArrayLayers = 1;
    Header.MipLevels = GenerateMipmaps ? ComputeMipChainCount(Image.Width, Image.Height) : 1u;
    Header.IsNormalMap = IsNormal ? 1u : 0u;
    Header.IsSrgb = IsSrgb ? 1u : 0u;
    if (IsHdr) {
        Header.PixelFormat = asset::CookedPixelFormat::RGBA16Float;
    } else if (!CompressBlocks || Semantic == TextureSemantic::UnrelatedChannels) {
        Header.PixelFormat = IsSrgb ? asset::CookedPixelFormat::RGBA8Srgb : asset::CookedPixelFormat::RGBA8Unorm;
    } else if (IsNormal) {
        Header.PixelFormat = asset::CookedPixelFormat::BC5Unorm;
    } else {
        Header.PixelFormat = IsSrgb ? asset::CookedPixelFormat::BC7Srgb : asset::CookedPixelFormat::BC7Unorm;
    }
    return Header;
}

[[nodiscard]] std::vector<f32> LinearHdrPixels(const DecodedImageRgba& Image) {
    if (!Image.PixelsRgba32F.empty()) {
        return Image.PixelsRgba32F;
    }
    std::vector<f32> Pixels(Image.PixelsRgba8.size());
    std::ranges::transform(Image.PixelsRgba8, Pixels.begin(), SrgbByteToLinear);
    return Pixels;
}

[[nodiscard]] std::vector<EncodedMip> EncodeHdrMips(const DecodedImageRgba& Image, u32 MipLevels) {
    std::vector<EncodedMip> Mips;
    std::vector<f32> Pixels = LinearHdrPixels(Image);
    ImageSize Size{.Width = Image.Width, .Height = Image.Height};
    while (true) {
        Mips.push_back(
            EncodedMip{.Width = Size.Width, .Height = Size.Height, .Bytes = ConvertFloat32ToRgba16FBytes(Pixels)}
        );
        if (Mips.size() == MipLevels) {
            return Mips;
        }
        const ImageSize NextSize = NextMipSize(Size);
        Pixels = DownsampleRgba32FMip(Pixels, Size, NextSize);
        Size = NextSize;
    }
}

[[nodiscard]] core::Result<std::vector<EncodedMip>> EncodeRgba8Mips(
    const DecodedImageRgba& Image,
    const asset::TextureHeaderBinaryDescription& Header
) {
    if (Image.PixelsRgba8.size() != static_cast<usize>(Image.Width) * static_cast<usize>(Image.Height) * 4u) {
        return core::Fail(core::ErrorCode::InvalidData, "RGBA8 buffer size mismatch");
    }
    const bool IsUncompressed = Header.PixelFormat == asset::CookedPixelFormat::RGBA8Srgb ||
        Header.PixelFormat == asset::CookedPixelFormat::RGBA8Unorm;
    std::vector<EncodedMip> Mips;
    std::vector<u8> Pixels = Image.PixelsRgba8;
    ImageSize Size{.Width = Image.Width, .Height = Image.Height};
    while (true) {
        core::Result<std::vector<u8>> Encoded = IsUncompressed
            ? core::Result<std::vector<u8>>(Pixels)
            : EncodeTextureBlocks(Pixels, Size.Width, Size.Height, Header.PixelFormat);
        if (!Encoded) {
            return core::Fail(Encoded.error());
        }
        Mips.push_back(EncodedMip{.Width = Size.Width, .Height = Size.Height, .Bytes = std::move(*Encoded)});
        if (Mips.size() == Header.MipLevels) {
            return Mips;
        }
        const ImageSize NextSize = NextMipSize(Size);
        Pixels = DownsampleRgba8Mip(Pixels, Size, NextSize, Header.IsSrgb != 0u, Header.IsNormalMap != 0u);
        Size = NextSize;
    }
}

}  // namespace

core::Result<CookedTexture> CookDecodedTexture(
    const DecodedImageRgba& SourceImage,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps,
    bool CompressBlocks
) {
    if (SourceImage.Width == 0 || SourceImage.Height == 0) {
        return core::Fail(core::ErrorCode::InvalidData, "Invalid zero-sized source image");
    }
    CookedTexture Result{};
    Result.Header = MakeTextureHeader(SourceImage, Semantic, GenerateMipmaps, CompressBlocks);
    const core::Result<std::vector<EncodedMip>> Mips =
        Result.Header.PixelFormat == asset::CookedPixelFormat::RGBA16Float
        ? core::Result<std::vector<EncodedMip>>(EncodeHdrMips(SourceImage, Result.Header.MipLevels))
        : EncodeRgba8Mips(SourceImage, Result.Header);
    if (!Mips) {
        return core::Fail(Mips.error());
    }

    std::vector<asset::AssetChunkWriteInput> Chunks{
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkTextureHeader,
            .Payload = core::BytesOf(Result.Header),
        },
    };
    for (const EncodedMip& Mip : *Mips) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkTextureMip,
                .Param0 = static_cast<u32>(Chunks.size() - 1u),
                .Param1 = (Mip.Width & 0xFFFFu) | ((Mip.Height & 0xFFFFu) << 16u),
                .Payload = Mip.Bytes,
            }
        );
    }
    const asset::AssetKind Kind =
        (Semantic == TextureSemantic::HdrEnvironment) ? asset::AssetKind::Environment : asset::AssetKind::Texture;
    core::Result<asset::SerializedAssetContainer> Container = asset::SerializeAssetContainer(Kind, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext("texture container"));
    }
    Result.ContainerBytes = std::move(Container->Bytes);
    Result.ContentHash = Container->ContentHash;
    return Result;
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

[[nodiscard]] core::Result<TextureSemantic> ReadImageSemantic(std::filesystem::path ImagePath) {
    const std::filesystem::path SidecarPath = ImagePath.replace_extension(".cook.json");
    std::error_code Ec;
    if (!std::filesystem::exists(SidecarPath, Ec)) {
        return TextureSemantic::BaseColorSrgb;
    }
    std::ifstream File(SidecarPath, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    const core::Result<ImageCookSidecar> Sidecar = ParseImageCookSidecar(Text);
    if (!Sidecar) {
        return core::Fail(Sidecar.error().WithContext(PathToUtf8(SidecarPath)));
    }
    return Sidecar->UnrelatedChannels ? TextureSemantic::UnrelatedChannels : TextureSemantic::BaseColorSrgb;
}

core::Result<CookedTexture> CookImageSource(
    std::span<const u8> Source,
    std::string_view Extension,
    TextureSemantic Semantic,
    bool GenerateMipmaps,
    bool CompressBlocks
) {
    const core::Uuid SourceHash = asset::ComputeContentHash128(Source);
    if (ToLowerAscii(Extension) != ".ies") {
        const core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(Source);
        if (!Decoded) {
            return core::Fail(Decoded.error());
        }
        return CookDecodedTexture(*Decoded, Semantic, SourceHash, GenerateMipmaps, CompressBlocks);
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
    const core::Result<TextureSemantic> Semantic = ReadImageSemantic(InPath);
    if (!Semantic) {
        return core::Fail(Semantic.error());
    }
    const core::Result<CookedTexture> Cooked =
        CookImageSource(Source, PathToUtf8(InPath.extension()), *Semantic, GenerateMipmaps, CompressBlocks);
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
