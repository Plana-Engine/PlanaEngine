#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetFormat.h"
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

struct TextureCookResult {
    bool Success = false;
    core::Uuid ContentHash{};
    asset::TextureHeaderBinaryDescription Header{};
    std::vector<u8> ContainerBytes;
    std::string ErrorMessage;
};

[[nodiscard]] bool DecodeImageBytes(
    std::span<const u8> EncodedBytes,
    DecodedImageRgba& OutImage,
    std::string& OutError
);

[[nodiscard]] bool DecodeImageFile(
    std::string_view PhysicalFilePath,
    DecodedImageRgba& OutImage,
    std::string& OutError
);

// Packs separate glTF Occlusion (R) and MetallicRoughness (G=Roughness, B=Metallic) images into
// a unified linear ORM RGBA8 image. Either input may be empty (defaults: Occlusion=1, Rough=1,
// Metallic=1 so material scalar factors multiply cleanly).
[[nodiscard]] DecodedImageRgba CombineOrmImages(
    const DecodedImageRgba* OcclusionImage,
    const DecodedImageRgba* MetallicRoughnessImage
);

[[nodiscard]] TextureCookResult CookDecodedTexture(
    const DecodedImageRgba& SourceImage,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps = true
);

[[nodiscard]] TextureCookResult CookTextureFromBytes(
    std::span<const u8> EncodedBytes,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps = true
);

// A standalone image (particle textures): .png, .jpg, .jpeg or .tga.
[[nodiscard]] bool IsImageSourceExtension(std::string_view Extension);

struct ImageCookSummary {
    bool Success = false;
    bool SkippedUpToDate = false;
    std::string LogicalKey;
    std::string CookedRelativePath;
    std::string ManifestPath;
    u32 Width = 0;
    u32 Height = 0;
    std::string ErrorMessage;
};

// Cooks one sRGB color image (with mips unless GenerateMipmaps is off) into OutputCookedDirectory under LogicalKey
// (default "engine://textures/<file stem>") and lists it in that folder's asset_manifest.json.
[[nodiscard]] ImageCookSummary CookImageFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedDirectory,
    std::string_view LogicalKey,
    bool GenerateMipmaps,
    bool ForceRecook
);

}  // namespace plana::cooker
