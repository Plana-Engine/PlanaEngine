#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

enum class TextureSemantic : u8 {
    BaseColorSrgb = 0,
    EmissiveSrgb = 1,
    NormalMapLinear = 2,
    LinearData = 3,
    HdrEnvironment = 4,
};

struct DecodedImageRgba {
    u32 Width = 0;
    u32 Height = 0;
    bool IsHdrFloat = false;
    std::vector<u8> PixelsRgba8;
    std::vector<f32> PixelsRgba32F;
};

struct CookedTexture {
    core::Uuid ContentHash{};
    asset::TextureHeaderBinaryDescription Header{};
    std::vector<u8> ContainerBytes;
};

[[nodiscard]] core::Result<DecodedImageRgba> DecodeImageBytes(std::span<const u8> EncodedBytes);

[[nodiscard]] core::Result<DecodedImageRgba> DecodeImageFile(std::string_view PhysicalFilePath);

// Packs separate glTF Occlusion (R) and MetallicRoughness (G=Roughness, B=Metallic) images into
// a unified linear ORM RGBA8 image. Either input may be empty (defaults: Occlusion=1, Rough=1,
// Metallic=1 so material scalar factors multiply cleanly).
[[nodiscard]] DecodedImageRgba CombineOrmImages(
    const DecodedImageRgba* OcclusionImage,
    const DecodedImageRgba* MetallicRoughnessImage
);

[[nodiscard]] core::Result<CookedTexture> CookDecodedTexture(
    const DecodedImageRgba& SourceImage,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps = true,
    bool CompressBlocks = false
);

// The normal map an ORM texture is shown with, and the material factors that scale the two.
struct OrmNormalMap {
    const DecodedImageRgba& Image;
    f32 Scale = 1.0f;
    f32 RoughnessFactor = 1.0f;
};

// Cooks an ORM image. Seen from afar a normal map's bumps average out, and without NormalMap the surface would turn
// smooth and glossy with them; with it, each mip of the roughness is widened by the bumps that mip can no longer show.
[[nodiscard]] core::Result<CookedTexture> CookOrmTexture(
    const DecodedImageRgba& OrmImage,
    const std::optional<OrmNormalMap>& NormalMap,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps,
    bool CompressBlocks
);

[[nodiscard]] core::Result<CookedTexture> CookTextureFromBytes(
    std::span<const u8> EncodedBytes,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps = true
);

[[nodiscard]] bool IsImageSourceExtension(std::string_view Extension);

struct ImageCookSummary {
    bool SkippedUpToDate = false;
    std::string LogicalKey;
    std::string CookedRelativePath;
    std::string ManifestPath;
    u32 Width = 0;
    u32 Height = 0;
};

[[nodiscard]] core::Result<ImageCookSummary> CookImageFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedDirectory,
    std::string_view LogicalKey,
    bool GenerateMipmaps,
    bool ForceRecook,
    bool CompressBlocks = false
);

}  // namespace plana::cooker
