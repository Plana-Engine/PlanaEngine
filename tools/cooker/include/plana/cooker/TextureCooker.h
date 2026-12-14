#pragma once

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

// CompressBlocks (shipping cooks only: encoding takes seconds per large texture) stores color and linear data as BC7
// and a normal map as BC5 (X and Y; shaders rebuild Z). HDR images stay RGBA16Float.
[[nodiscard]] core::Result<CookedTexture> CookDecodedTexture(
    const DecodedImageRgba& SourceImage,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps = true,
    bool CompressBlocks = false
);

[[nodiscard]] core::Result<CookedTexture> CookTextureFromBytes(
    std::span<const u8> EncodedBytes,
    TextureSemantic Semantic,
    const core::Uuid& SourceHash,
    bool GenerateMipmaps = true
);

// A standalone image (particle textures, light cookies): .png, .jpg, .jpeg or .tga, or an IES light profile (.ies).
[[nodiscard]] bool IsImageSourceExtension(std::string_view Extension);

struct ImageCookSummary {
    bool SkippedUpToDate = false;
    std::string LogicalKey;
    std::string CookedRelativePath;
    std::string ManifestPath;
    u32 Width = 0;
    u32 Height = 0;
};

// Cooks one sRGB color image (with mips unless GenerateMipmaps is off; BC7 with CompressBlocks), or the linear lookup
// texture of an IES light profile (BakeIesProfileImage, no mips, never compressed), into OutputCookedDirectory under
// LogicalKey (default "engine://textures/<file stem>") and lists it in that folder's asset_manifest.json.
[[nodiscard]] core::Result<ImageCookSummary> CookImageFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedDirectory,
    std::string_view LogicalKey,
    bool GenerateMipmaps,
    bool ForceRecook,
    bool CompressBlocks = false
);

}  // namespace plana::cooker
