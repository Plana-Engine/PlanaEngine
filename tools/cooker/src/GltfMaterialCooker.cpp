#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "GltfCookJob.h"
#include "plana/asset/MaterialRule.h"
#include "plana/cooker/CookSidecar.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"

namespace plana::cooker {

namespace {

bool ExtractEncodedImageBytes(
    const fastgltf::Asset& GltfAsset,
    usize ImageIndex,
    const std::filesystem::path& BaseDirectory,
    std::vector<u8>& OutBytes
) {
    OutBytes.clear();
    if (ImageIndex >= GltfAsset.images.size()) {
        return false;
    }

    const fastgltf::Image& Image = GltfAsset.images[ImageIndex];
    return std::visit(
        [&](const auto& Source) -> bool {
            using SourceType = std::decay_t<decltype(Source)>;
            if constexpr (
                std::is_same_v<SourceType, fastgltf::sources::Array> ||
                std::is_same_v<SourceType, fastgltf::sources::Vector> ||
                std::is_same_v<SourceType, fastgltf::sources::ByteView>
            ) {
                OutBytes.resize(Source.bytes.size());
                if (!Source.bytes.empty()) {
                    std::memcpy(OutBytes.data(), Source.bytes.data(), Source.bytes.size());
                }
                return !OutBytes.empty();
            } else if constexpr (std::is_same_v<SourceType, fastgltf::sources::BufferView>) {
                if (Source.bufferViewIndex >= GltfAsset.bufferViews.size()) {
                    return false;
                }
                const fastgltf::BufferView& View = GltfAsset.bufferViews[Source.bufferViewIndex];
                if (View.bufferIndex >= GltfAsset.buffers.size()) {
                    return false;
                }
                const fastgltf::Buffer& Buffer = GltfAsset.buffers[View.bufferIndex];
                return std::visit(
                    [&](const auto& BufferData) -> bool {
                        using BufferSourceType = std::decay_t<decltype(BufferData)>;
                        if constexpr (
                            std::is_same_v<BufferSourceType, fastgltf::sources::Array> ||
                            std::is_same_v<BufferSourceType, fastgltf::sources::Vector> ||
                            std::is_same_v<BufferSourceType, fastgltf::sources::ByteView>
                        ) {
                            if (View.byteOffset + View.byteLength > BufferData.bytes.size()) {
                                return false;
                            }
                            OutBytes.resize(View.byteLength);
                            std::memcpy(OutBytes.data(), BufferData.bytes.data() + View.byteOffset, View.byteLength);
                            return !OutBytes.empty();
                        } else {
                            return false;
                        }
                    },
                    Buffer.data
                );
            } else if constexpr (std::is_same_v<SourceType, fastgltf::sources::URI>) {
                const std::filesystem::path RelativeUri = Source.uri->fspath();
                if (RelativeUri.empty() || RelativeUri.is_absolute() || RelativeUri.has_root_name() ||
                    RelativeUri.has_root_directory()) {
                    return false;
                }
                for (const auto& Part : RelativeUri) {
                    if (Part == "..") {
                        return false;
                    }
                }
                const std::filesystem::path Candidate = BaseDirectory / RelativeUri;
                std::ifstream File(Candidate, std::ios::binary | std::ios::ate);
                if (!File.is_open()) {
                    return false;
                }
                const std::streamsize Size = File.tellg();
                if (Size <= 0) {
                    return false;
                }
                OutBytes.resize(static_cast<usize>(Size));
                File.seekg(0, std::ios::beg);
                return static_cast<bool>(File.read(reinterpret_cast<char*>(OutBytes.data()), Size));
            } else {
                return false;
            }
        },
        Image.data
    );
}

}  // namespace

asset::MaterialPartRole InferMaterialPartRole(std::string_view MaterialName) {
    const std::string Lower = ToLowerAscii(MaterialName);
    const auto Has = [&Lower](std::string_view Token) {
        return Lower.find(Token) != std::string::npos;
    };

    // Eyebrow / eyelash / eyeline overlays are tested before the generic eye & face keywords.
    if (Has("brow") || Has("eyelash") || Has("eyeline") || Has("lash")) {
        return asset::MaterialPartRole::Brow;
    }
    if (Has("_eye") || Has("eye_") || Has("iris") || Has("pupil") || Has("sclera") || Lower == "eye") {
        return asset::MaterialPartRole::Eye;
    }
    if (Has("hair") || Has("bangs") || Has("ponytail")) {
        return asset::MaterialPartRole::Hair;
    }
    // VRoid: `F00_000_00_Face_00_SKIN` is the face skin, `F00_000_00_FaceMouth_00_FACE` the mouth interior.
    if (Has("facemouth") || Has("mouth") || Has("teeth") || Has("tongue")) {
        return asset::MaterialPartRole::Skin;
    }
    if (Has("face") || Has("head")) {
        return asset::MaterialPartRole::Face;
    }
    if (Has("skin") || Has("body")) {
        return asset::MaterialPartRole::Skin;
    }
    if (Has("metal") || Has("armor") || Has("buckle") || Has("zipper")) {
        return asset::MaterialPartRole::Metal;
    }
    if (Has("cloth") || Has("tops") || Has("bottoms") || Has("shoes") || Has("onepiece") || Has("accessory")) {
        return asset::MaterialPartRole::Cloth;
    }
    return asset::MaterialPartRole::None;
}

core::Result<CookedMaterial> CookMaterialData(const asset::MaterialAssetData& Material, const core::Uuid& SourceHash) {
    CookedMaterial Result{};

    core::Json MetaJson{
        {"source_name", Material.SourceName},
        {"albedo_path", Material.AlbedoTexturePath},
        {"normal_path", Material.NormalTexturePath},
        {"orm_path", Material.OrmTexturePath},
        {"emissive_path", Material.EmissiveTexturePath},
        {"custom_path", Material.CustomTexturePath},
        {"ramp_path", Material.RampTexturePath},
        {"face_sdf_path", Material.FaceSdfTexturePath},
        {"matcap_path", Material.MatCapTexturePath},
        {"detail_normal_path", Material.DetailNormalTexturePath},
        {"toon_control_path", Material.ToonControlTexturePath},
    };
    if (!Material.CustomShaderPath.empty()) {
        MetaJson["custom_shader_path"] = Material.CustomShaderPath;
    }
    const std::string MetaText = core::ToCompactJsonText(MetaJson);

    const std::array<asset::AssetChunkWriteInput, 2> Chunks = {{
        {
            .ChunkId = asset::ChunkMaterialHeader,
            .Payload = core::BytesOf(Material.Description),
        },
        {
            .ChunkId = asset::ChunkJsonMetadata,
            .Payload = core::TextBytes(MetaText),
        },
    }};

    core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(asset::AssetKind::Material, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext("material container"));
    }
    Result.ContainerBytes = std::move(Container->Bytes);
    Result.ContentHash = Container->ContentHash;

    return Result;
}

const DecodedImageRgba* GltfCookJob::TryGetDecodedGltfTextureImage(usize GltfTextureIndex) {
    if (GltfTextureIndex >= Gltf.textures.size() || !Gltf.textures[GltfTextureIndex].imageIndex.has_value()) {
        return nullptr;
    }
    const usize ImageIndex = *Gltf.textures[GltfTextureIndex].imageIndex;
    if (const auto Found = DecodedImages.find(ImageIndex); Found != DecodedImages.end()) {
        return &Found->second;
    }
    std::vector<u8> Encoded;
    if (!ExtractEncodedImageBytes(Gltf, ImageIndex, BaseDirectory, Encoded)) {
        PLANA_LOG_WARN("Image {} of '{}' is left out: its data cannot be read", ImageIndex, Prefix);
        return nullptr;
    }
    core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(Encoded);
    if (!Decoded) {
        PLANA_LOG_WARN("Image {} of '{}' is left out: {}", ImageIndex, Prefix, Decoded.error().Message);
        return nullptr;
    }
    return &DecodedImages.emplace(ImageIndex, std::move(Decoded).value()).first->second;
}

core::Result<core::Uuid> GltfCookJob::CookAndSaveTexture(
    const DecodedImageRgba& Image,
    TextureSemantic Semantic,
    const std::string& LogicalPath,
    bool GenerateMipmaps
) {
    const core::Result<CookedTexture> Cooked = CookDecodedTexture(
        Image,
        Semantic,
        core::Uuid::FromName(LogicalPath),
        GenerateMipmaps,
        Options.CompressTextures
    );
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }
    if (core::Result<void> Saved =
            SaveCookedContainer(LogicalPath, asset::AssetKind::Texture, Cooked->ContentHash, Cooked->ContainerBytes);
        !Saved) {
        return core::Fail(std::move(Saved).error());
    }
    ++Summary.TexturesCooked;
    return Cooked->ContentHash;
}

void GltfCookJob::CookGltfTexture(
    usize GltfTextureIndex,
    TextureSemantic Semantic,
    std::string_view RoleSuffix,
    std::string& OutLogicalPath,
    std::array<u64, 2>& OutHash
) {
    const auto Key = std::make_pair(GltfTextureIndex, static_cast<u8>(Semantic));
    auto Cooked = CookedTextureCache.find(Key);
    if (Cooked == CookedTextureCache.end()) {
        const DecodedImageRgba* const Image = TryGetDecodedGltfTextureImage(GltfTextureIndex);
        if (Image == nullptr) {
            return;
        }
        const std::string LogicalPath = std::format("{}/tex_{}_{}", Prefix, GltfTextureIndex, RoleSuffix);
        const core::Result<core::Uuid> Hash =
            CookAndSaveTexture(*Image, Semantic, LogicalPath, Options.GenerateMipmaps);
        if (!Hash) {
            PLANA_LOG_WARN("Texture '{}' is left out: {}", LogicalPath, Hash.error().Message);
            return;
        }
        Cooked = CookedTextureCache.emplace(Key, std::make_pair(LogicalPath, *Hash)).first;
    }
    OutLogicalPath = Cooked->second.first;
    OutHash = {Cooked->second.second.High, Cooked->second.second.Low};
}

core::Result<void> GltfCookJob::LoadCookSidecar() {
    std::filesystem::path SidecarPath = GltfPath;
    SidecarPath.replace_extension(".cook.json");
    std::error_code Ec;
    if (!std::filesystem::exists(SidecarPath, Ec)) {
        return {};
    }
    std::ifstream SidecarFile(SidecarPath, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(SidecarFile), std::istreambuf_iterator<char>()};
    core::Result<CookSidecar> Parsed = ParseCookSidecar(Text);
    if (!Parsed) {
        return core::Fail(
            std::move(Parsed).error().WithContext(
                std::format("Invalid cook sidecar '{}'", SidecarPath.generic_string())
            )
        );
    }
    Sidecar = std::move(Parsed).value();
    return {};
}

void GltfCookJob::CookSidecarTexture(
    const std::string& RelativeFile,
    TextureSemantic Semantic,
    bool AllowMipmaps,
    std::string& OutLogicalPath,
    std::array<u64, 2>& OutHash
) {
    const auto Key = std::make_pair(RelativeFile, static_cast<u8>(Semantic));
    auto Cooked = CookedSidecarTextureCache.find(Key);
    if (Cooked == CookedSidecarTextureCache.end()) {
        const core::Result<DecodedImageRgba> Image = DecodeImageFile((BaseDirectory / RelativeFile).generic_string());
        if (!Image) {
            PLANA_LOG_WARN("Sidecar texture '{}' failed to decode: {}", RelativeFile, Image.error().Message);
            return;
        }
        std::string FileStem = std::filesystem::path(RelativeFile).stem().generic_string();
        std::ranges::replace_if(
            FileStem,
            [](char Character) {
                return std::isalnum(static_cast<u8>(Character)) == 0;
            },
            '_'
        );
        const std::string LogicalPath = std::format(
            "{}/tex_side_{}_{:08x}_{}",
            Prefix,
            FileStem,
            static_cast<u32>(core::Uuid::FromName(RelativeFile).High >> 32u),
            static_cast<u32>(Semantic)
        );
        const core::Result<core::Uuid> Hash =
            CookAndSaveTexture(*Image, Semantic, LogicalPath, Options.GenerateMipmaps && AllowMipmaps);
        if (!Hash) {
            PLANA_LOG_WARN("Sidecar texture '{}' is left out: {}", RelativeFile, Hash.error().Message);
            return;
        }
        Cooked = CookedSidecarTextureCache.emplace(Key, std::make_pair(LogicalPath, *Hash)).first;
    }
    OutLogicalPath = Cooked->second.first;
    OutHash = {Cooked->second.second.High, Cooked->second.second.Low};
}

void GltfCookJob::ApplySidecarMaterialOverrides(std::string_view MaterialName, asset::MaterialAssetData& MaterialData) {
    const std::string LowerName = ToLowerAscii(MaterialName);
    for (const CookSidecarMaterialRule& Rule : Sidecar.Materials) {
        if (Rule.Name.has_value()) {
            if (ToLowerAscii(*Rule.Name) != LowerName) {
                continue;
            }
        } else {
            const std::string Match = ToLowerAscii(Rule.Match);
            if (Match != "*" && LowerName.find(Match) == std::string::npos) {
                continue;
            }
        }
        core::Result<asset::MaterialBinaryDescription> Patched =
            asset::ApplyMaterialRuleFields(Rule.LookFields, MaterialData.Description);
        if (!Patched) {
            PLANA_LOG_WARN("Sidecar rule for material '{}' skipped: {}", MaterialName, Patched.error().Message);
            continue;
        }
        MaterialData.Description = *Patched;
        if (!Rule.FaceSdf.empty()) {
            CookSidecarTexture(
                Rule.FaceSdf,
                TextureSemantic::LinearData,
                false,
                MaterialData.FaceSdfTexturePath,
                MaterialData.Description.FaceSdfTextureHash
            );
        }
        if (!Rule.Ramp.empty()) {
            CookSidecarTexture(
                Rule.Ramp,
                TextureSemantic::BaseColorSrgb,
                false,
                MaterialData.RampTexturePath,
                MaterialData.Description.RampTextureHash
            );
        }
        if (!Rule.MatCap.empty()) {
            CookSidecarTexture(
                Rule.MatCap,
                TextureSemantic::BaseColorSrgb,
                false,
                MaterialData.MatCapTexturePath,
                MaterialData.Description.MatCapTextureHash
            );
        }
        if (!Rule.DetailNormal.empty()) {
            CookSidecarTexture(
                Rule.DetailNormal,
                TextureSemantic::NormalMapLinear,
                true,
                MaterialData.DetailNormalTexturePath,
                MaterialData.Description.DetailNormalTextureHash
            );
        }
        if (!Rule.ToonControl.empty()) {
            CookSidecarTexture(
                Rule.ToonControl,
                TextureSemantic::LinearData,
                true,
                MaterialData.ToonControlTexturePath,
                MaterialData.Description.ToonControlTextureHash
            );
        }
    }
}

core::Result<void> GltfCookJob::CookMaterials() {
    MaterialResultPaths.reserve(std::max<usize>(1u, Gltf.materials.size()));
    for (usize MaterialIndex = 0; MaterialIndex < Gltf.materials.size(); ++MaterialIndex) {
        if (core::Result<void> Step = CookMaterial(MaterialIndex); !Step) {
            return Step;
        }
    }
    if (MaterialResultPaths.empty()) {
        core::Result<std::string> FallbackMaterial = EnsureDefaultMaterialPath();
        if (!FallbackMaterial) {
            return core::Fail(std::move(FallbackMaterial).error());
        }
        MaterialResultPaths.push_back(*std::move(FallbackMaterial));
    }
    return {};
}

namespace {

[[nodiscard]] asset::MaterialAlphaMode ToMaterialAlphaMode(fastgltf::AlphaMode Mode) {
    switch (Mode) {
        case fastgltf::AlphaMode::Mask:
            return asset::MaterialAlphaMode::Mask;
        case fastgltf::AlphaMode::Blend:
            return asset::MaterialAlphaMode::Blend;
        case fastgltf::AlphaMode::Opaque:
            break;
    }
    return asset::MaterialAlphaMode::Opaque;
}

[[nodiscard]] asset::MaterialBinaryDescription ReadMaterialFactors(const fastgltf::Material& Source) {
    asset::MaterialBinaryDescription Out{};
    Out.BaseColorFactor = {
        Source.pbrData.baseColorFactor[0],
        Source.pbrData.baseColorFactor[1],
        Source.pbrData.baseColorFactor[2],
        Source.pbrData.baseColorFactor[3],
    };
    Out.MetallicFactor = Source.pbrData.metallicFactor;
    Out.RoughnessFactor = Source.pbrData.roughnessFactor;
    Out.EmissiveFactor = {
        Source.emissiveFactor[0] * Source.emissiveStrength,
        Source.emissiveFactor[1] * Source.emissiveStrength,
        Source.emissiveFactor[2] * Source.emissiveStrength,
    };
    Out.AlphaMode = ToMaterialAlphaMode(Source.alphaMode);
    Out.AlphaCutoff = Source.alphaCutoff;
    Out.DoubleSided = Source.doubleSided ? 1u : 0u;
    Out.ShadingModel = Source.unlit ? asset::ShadingModelId::Unlit : asset::ShadingModelId::LitPbr;
    Out.Ior = Source.ior;
    if (Source.specular.has_value()) {
        Out.SpecularFactor = Source.specular->specularFactor;
        Out.SpecularColorFactor = {
            Source.specular->specularColorFactor[0],
            Source.specular->specularColorFactor[1],
            Source.specular->specularColorFactor[2],
        };
    }
    if (Source.clearcoat.has_value()) {
        Out.ClearcoatFactor = Source.clearcoat->clearcoatFactor;
        Out.ClearcoatRoughnessFactor = Source.clearcoat->clearcoatRoughnessFactor;
    }
    if (Source.normalTexture.has_value()) {
        Out.NormalScale = Source.normalTexture->scale;
    }
    if (Source.occlusionTexture.has_value()) {
        Out.OcclusionStrength = Source.occlusionTexture->strength;
    }
    return Out;
}

void SetToonPartRole(std::string_view MaterialName, asset::MaterialBinaryDescription& Material) {
    Material.PartRole = InferMaterialPartRole(MaterialName);
    const std::string LowerName = ToLowerAscii(MaterialName);
    if (Material.PartRole == asset::MaterialPartRole::Eye &&
        (LowerName.contains("iris") || LowerName.contains("pupil"))) {
        Material.ToonFlags |= asset::MaterialToonFlags::EyeParallax;
    }
}

}  // namespace

// The MToon extension wins over the KHR_materials_unlit fallback that VRM files carry next to it.
void GltfCookJob::ApplyVrmMaterialHint(const VrmMaterialHint& Hint, asset::MaterialAssetData& MaterialData) {
    asset::MaterialBinaryDescription& Material = MaterialData.Description;
    if (Hint.IsMToon) {
        Material.ShadingModel = asset::ShadingModelId::Toon;
        Material.CustomParams = Hint.CustomParams;
        if (Hint.HasShadeColor) {
            Material.ShadeColorFactor = {Hint.ShadeColor[0], Hint.ShadeColor[1], Hint.ShadeColor[2], 1.0f};
            Material.ToonFlags |= asset::MaterialToonFlags::HasShadeColor;
        }
        if (Hint.ShadeMultiplyTextureIndex >= 0) {
            CookGltfTexture(
                static_cast<usize>(Hint.ShadeMultiplyTextureIndex),
                TextureSemantic::BaseColorSrgb,
                "shade",
                MaterialData.CustomTexturePath,
                Material.CustomTextureHash
            );
        }
    }
    if (Hint.OverrideAlphaMode) {
        Material.AlphaMode = Hint.AlphaMode;
        Material.AlphaCutoff = Hint.AlphaCutoff;
    }
    if (Hint.OverrideDoubleSided) {
        Material.DoubleSided = Hint.DoubleSided ? 1u : 0u;
    }
}

void GltfCookJob::CookOrmTexture(
    const fastgltf::Material& SourceMaterial,
    usize MaterialIndex,
    asset::MaterialAssetData& MaterialData
) {
    const auto& MetallicRoughness = SourceMaterial.pbrData.metallicRoughnessTexture;
    const auto& Occlusion = SourceMaterial.occlusionTexture;
    const DecodedImageRgba* const MetallicRoughnessImage =
        MetallicRoughness.has_value() ? TryGetDecodedGltfTextureImage(MetallicRoughness->textureIndex) : nullptr;
    const DecodedImageRgba* const OcclusionImage =
        Occlusion.has_value() ? TryGetDecodedGltfTextureImage(Occlusion->textureIndex) : nullptr;
    if (MetallicRoughnessImage == nullptr && OcclusionImage == nullptr) {
        return;
    }
    const std::string LogicalPath = std::format("{}/orm_mat_{}", Prefix, MaterialIndex);
    const core::Result<core::Uuid> Hash = CookAndSaveTexture(
        CombineOrmImages(OcclusionImage, MetallicRoughnessImage),
        TextureSemantic::LinearData,
        LogicalPath,
        Options.GenerateMipmaps
    );
    if (!Hash) {
        PLANA_LOG_WARN("Texture '{}' is left out: {}", LogicalPath, Hash.error().Message);
        return;
    }
    MaterialData.OrmTexturePath = LogicalPath;
    MaterialData.Description.OrmTextureHash = {Hash->High, Hash->Low};
}

namespace {

void WarnIfUvIsNotApplied(const fastgltf::TextureInfo& Texture, std::string_view Slot, std::string_view MaterialName) {
    if (Texture.texCoordIndex != 0u || Texture.transform.has_value()) {
        PLANA_LOG_WARN(
            "Material '{}': the {} texture uses another UV set or KHR_texture_transform, which are not cooked; bake it "
            "into the first UV set",
            MaterialName,
            Slot
        );
    }
}

void WarnAboutUvsNotApplied(const fastgltf::Material& Material) {
    const auto Check = [&Material](const auto& Texture, std::string_view Slot) {
        if (Texture.has_value()) {
            WarnIfUvIsNotApplied(*Texture, Slot, Material.name);
        }
    };
    Check(Material.pbrData.baseColorTexture, "base color");
    Check(Material.pbrData.metallicRoughnessTexture, "metallic roughness");
    Check(Material.normalTexture, "normal");
    Check(Material.occlusionTexture, "occlusion");
    Check(Material.emissiveTexture, "emissive");
}

}  // namespace

core::Result<void> GltfCookJob::CookMaterial(usize MaterialIndex) {
    const fastgltf::Material& SourceMaterial = Gltf.materials[MaterialIndex];
    WarnAboutUvsNotApplied(SourceMaterial);
    asset::MaterialAssetData MaterialData{};
    MaterialData.LogicalPath = std::format("{}/mat_{}", Prefix, MaterialIndex);
    MaterialData.SourceName = std::string(SourceMaterial.name);
    MaterialData.Description = ReadMaterialFactors(SourceMaterial);
    if (MaterialIndex < VrmMeta.MaterialHints.size()) {
        ApplyVrmMaterialHint(VrmMeta.MaterialHints[MaterialIndex], MaterialData);
    }

    if (const auto& BaseColor = SourceMaterial.pbrData.baseColorTexture; BaseColor.has_value()) {
        CookGltfTexture(
            BaseColor->textureIndex,
            TextureSemantic::BaseColorSrgb,
            "albedo",
            MaterialData.AlbedoTexturePath,
            MaterialData.Description.AlbedoTextureHash
        );
    }
    if (const auto& Normal = SourceMaterial.normalTexture; Normal.has_value()) {
        CookGltfTexture(
            Normal->textureIndex,
            TextureSemantic::NormalMapLinear,
            "normal",
            MaterialData.NormalTexturePath,
            MaterialData.Description.NormalTextureHash
        );
    }
    if (const auto& Emissive = SourceMaterial.emissiveTexture; Emissive.has_value()) {
        CookGltfTexture(
            Emissive->textureIndex,
            TextureSemantic::EmissiveSrgb,
            "emissive",
            MaterialData.EmissiveTexturePath,
            MaterialData.Description.EmissiveTextureHash
        );
    }
    CookOrmTexture(SourceMaterial, MaterialIndex, MaterialData);

    if (MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon) {
        SetToonPartRole(MaterialData.SourceName, MaterialData.Description);
    }
    ApplySidecarMaterialOverrides(MaterialData.SourceName, MaterialData);

    const core::Result<CookedMaterial> Cooked =
        CookMaterialData(MaterialData, core::Uuid::FromName(MaterialData.LogicalPath));
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }
    if (core::Result<void> Saved = SaveCookedContainer(
            MaterialData.LogicalPath,
            asset::AssetKind::Material,
            Cooked->ContentHash,
            Cooked->ContainerBytes
        );
        !Saved) {
        return Saved;
    }
    ++Summary.MaterialsCooked;
    MaterialResultPaths.push_back(MaterialData.LogicalPath);
    MaterialResultIsToon.push_back(MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon);
    return {};
}

core::Result<std::string> GltfCookJob::EnsureDefaultMaterialPath() {
    if (!DefaultMaterialPath.empty()) {
        return DefaultMaterialPath;
    }
    asset::MaterialAssetData DefaultMaterial{};
    DefaultMaterial.LogicalPath = Prefix + "/mat_default";
    const core::Result<CookedMaterial> MaterialResult =
        CookMaterialData(DefaultMaterial, core::Uuid::FromName(DefaultMaterial.LogicalPath));
    if (!MaterialResult) {
        return core::Fail(MaterialResult.error().WithContext("default material"));
    }
    if (core::Result<void> Saved = SaveCookedContainer(
            DefaultMaterial.LogicalPath,
            asset::AssetKind::Material,
            MaterialResult->ContentHash,
            MaterialResult->ContainerBytes
        );
        !Saved) {
        return core::Fail(std::move(Saved).error().WithContext("default material"));
    }
    ++Summary.MaterialsCooked;
    DefaultMaterialPath = DefaultMaterial.LogicalPath;
    return DefaultMaterialPath;
}

}  // namespace plana::cooker
