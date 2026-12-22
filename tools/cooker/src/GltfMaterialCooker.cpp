#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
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
        return nullptr;
    }
    core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(Encoded);
    if (!Decoded) {
        return nullptr;
    }
    auto [InsertedIt, Inserted] = DecodedImages.emplace(ImageIndex, std::move(Decoded).value());
    (void)Inserted;
    return &InsertedIt->second;
}

bool GltfCookJob::CookSingleTextureSlot(
    usize GltfTextureIndex,
    TextureSemantic Semantic,
    std::string_view RoleSuffix,
    std::string& OutLogicalPath,
    core::Uuid& OutHash
) {
    const auto Key = std::make_pair(GltfTextureIndex, static_cast<u8>(Semantic));
    if (const auto Found = CookedTextureCache.find(Key); Found != CookedTextureCache.end()) {
        OutLogicalPath = Found->second.first;
        OutHash = Found->second.second;
        return true;
    }

    const DecodedImageRgba* Decoded = TryGetDecodedGltfTextureImage(GltfTextureIndex);
    if (Decoded == nullptr) {
        return false;
    }

    const std::string LogicalTexture = std::format("{}/tex_{}_{}", Prefix, GltfTextureIndex, RoleSuffix);
    const core::Uuid SourceHash = core::Uuid::FromName(LogicalTexture);
    const core::Result<CookedTexture> TextureResult =
        CookDecodedTexture(*Decoded, Semantic, SourceHash, Options.GenerateMipmaps, Options.CompressTextures);
    if (!TextureResult) {
        PLANA_LOG_WARN("Texture '{}' is left out: {}", LogicalTexture, TextureResult.error().Message);
        return false;
    }
    if (const core::Result<void> Saved = SaveCookedContainer(
            LogicalTexture,
            asset::AssetKind::Texture,
            TextureResult->ContentHash,
            TextureResult->ContainerBytes
        );
        !Saved) {
        PLANA_LOG_WARN("Texture '{}' is left out: {}", LogicalTexture, Saved.error().Message);
        return false;
    }
    ++Summary.TexturesCooked;
    CookedTextureCache[Key] = {LogicalTexture, TextureResult->ContentHash};
    OutLogicalPath = LogicalTexture;
    OutHash = TextureResult->ContentHash;
    return true;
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

bool GltfCookJob::CookSidecarTexture(
    const std::string& RelativeFile,
    TextureSemantic Semantic,
    bool AllowMipmaps,
    std::string& OutLogicalPath,
    std::array<u64, 2>& OutHash
) {
    const auto Key = std::make_pair(RelativeFile, static_cast<u8>(Semantic));
    if (const auto Found = CookedSidecarTextureCache.find(Key); Found != CookedSidecarTextureCache.end()) {
        OutLogicalPath = Found->second.first;
        OutHash = {Found->second.second.High, Found->second.second.Low};
        return true;
    }
    const std::filesystem::path PhysicalFile = BaseDirectory / std::filesystem::path(RelativeFile);
    const core::Result<DecodedImageRgba> Decoded = DecodeImageFile(PhysicalFile.generic_string());
    if (!Decoded) {
        PLANA_LOG_WARN("Sidecar texture '{}' failed to decode: {}", RelativeFile, Decoded.error().Message);
        return false;
    }
    std::string Sanitized = std::filesystem::path(RelativeFile).stem().generic_string();
    for (char& Ch : Sanitized) {
        if (std::isalnum(static_cast<u8>(Ch)) == 0) {
            Ch = '_';
        }
    }
    const std::string LogicalTexture = std::format("{}/tex_side_{}_{}", Prefix, Sanitized, static_cast<u32>(Semantic));
    // LUT-style textures (ramps, SDF thresholds, MatCaps) are sampled at mip 0 only; surface-mapped textures (detail
    // normals, Toon control maps) use mips when mipmaps are enabled.
    const bool GenerateMips = Options.GenerateMipmaps && AllowMipmaps;
    const core::Result<CookedTexture> TextureResult = CookDecodedTexture(
        *Decoded,
        Semantic,
        core::Uuid::FromName(LogicalTexture),
        GenerateMips,
        Options.CompressTextures
    );
    if (!TextureResult) {
        PLANA_LOG_WARN("Sidecar texture '{}' is left out: {}", RelativeFile, TextureResult.error().Message);
        return false;
    }
    if (const core::Result<void> Saved = SaveCookedContainer(
            LogicalTexture,
            asset::AssetKind::Texture,
            TextureResult->ContentHash,
            TextureResult->ContainerBytes
        );
        !Saved) {
        PLANA_LOG_WARN("Sidecar texture '{}' is left out: {}", RelativeFile, Saved.error().Message);
        return false;
    }
    ++Summary.TexturesCooked;
    CookedSidecarTextureCache[Key] = {LogicalTexture, TextureResult->ContentHash};
    OutLogicalPath = LogicalTexture;
    OutHash = {TextureResult->ContentHash.High, TextureResult->ContentHash.Low};
    return true;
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
            (void)CookSidecarTexture(
                Rule.FaceSdf,
                TextureSemantic::LinearData,
                false,
                MaterialData.FaceSdfTexturePath,
                MaterialData.Description.FaceSdfTextureHash
            );
        }
        if (!Rule.Ramp.empty()) {
            (void)CookSidecarTexture(
                Rule.Ramp,
                TextureSemantic::BaseColorSrgb,
                false,
                MaterialData.RampTexturePath,
                MaterialData.Description.RampTextureHash
            );
        }
        if (!Rule.MatCap.empty()) {
            (void)CookSidecarTexture(
                Rule.MatCap,
                TextureSemantic::BaseColorSrgb,
                false,
                MaterialData.MatCapTexturePath,
                MaterialData.Description.MatCapTextureHash
            );
        }
        if (!Rule.DetailNormal.empty()) {
            (void)CookSidecarTexture(
                Rule.DetailNormal,
                TextureSemantic::NormalMapLinear,
                true,
                MaterialData.DetailNormalTexturePath,
                MaterialData.Description.DetailNormalTextureHash
            );
        }
        if (!Rule.ToonControl.empty()) {
            (void)CookSidecarTexture(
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

core::Result<void> GltfCookJob::CookMaterial(usize MaterialIndex) {
    const fastgltf::Material& SourceMaterial = Gltf.materials[MaterialIndex];
    asset::MaterialAssetData MaterialData{};
    MaterialData.LogicalPath = std::format("{}/mat_{}", Prefix, MaterialIndex);

    MaterialData.Description.BaseColorFactor = {
        SourceMaterial.pbrData.baseColorFactor[0],
        SourceMaterial.pbrData.baseColorFactor[1],
        SourceMaterial.pbrData.baseColorFactor[2],
        SourceMaterial.pbrData.baseColorFactor[3],
    };
    MaterialData.Description.MetallicFactor = SourceMaterial.pbrData.metallicFactor;
    MaterialData.Description.RoughnessFactor = SourceMaterial.pbrData.roughnessFactor;
    MaterialData.Description.EmissiveFactor = {
        SourceMaterial.emissiveFactor[0] * SourceMaterial.emissiveStrength,
        SourceMaterial.emissiveFactor[1] * SourceMaterial.emissiveStrength,
        SourceMaterial.emissiveFactor[2] * SourceMaterial.emissiveStrength,
    };
    MaterialData.Description.AlphaCutoff = SourceMaterial.alphaCutoff;
    MaterialData.Description.DoubleSided = SourceMaterial.doubleSided ? 1u : 0u;
    MaterialData.Description.ShadingModel =
        SourceMaterial.unlit ? asset::ShadingModelId::Unlit : asset::ShadingModelId::LitPbr;
    MaterialData.Description.Ior = SourceMaterial.ior;
    if (SourceMaterial.specular.has_value()) {
        MaterialData.Description.SpecularFactor = SourceMaterial.specular->specularFactor;
        MaterialData.Description.SpecularColorFactor = {
            SourceMaterial.specular->specularColorFactor[0],
            SourceMaterial.specular->specularColorFactor[1],
            SourceMaterial.specular->specularColorFactor[2],
        };
    }
    if (SourceMaterial.clearcoat.has_value()) {
        MaterialData.Description.ClearcoatFactor = SourceMaterial.clearcoat->clearcoatFactor;
        MaterialData.Description.ClearcoatRoughnessFactor = SourceMaterial.clearcoat->clearcoatRoughnessFactor;
    }

    switch (SourceMaterial.alphaMode) {
        case fastgltf::AlphaMode::Mask:
            MaterialData.Description.AlphaMode = asset::MaterialAlphaMode::Mask;
            break;
        case fastgltf::AlphaMode::Blend:
            MaterialData.Description.AlphaMode = asset::MaterialAlphaMode::Blend;
            break;
        case fastgltf::AlphaMode::Opaque:
        default:
            MaterialData.Description.AlphaMode = asset::MaterialAlphaMode::Opaque;
            break;
    }

    if (MaterialIndex < VrmMeta.MaterialHints.size()) {
        const VrmMaterialHint& Hint = VrmMeta.MaterialHints[MaterialIndex];
        if (Hint.IsMToon) {
            // VRMC_materials_mtoon takes precedence over fallback KHR_materials_unlit!
            MaterialData.Description.ShadingModel = asset::ShadingModelId::Toon;
            MaterialData.Description.CustomParams = Hint.CustomParams;
            if (Hint.HasShadeColor) {
                MaterialData.Description
                    .ShadeColorFactor = {Hint.ShadeColor[0], Hint.ShadeColor[1], Hint.ShadeColor[2], 1.0f};
                MaterialData.Description.ToonFlags |= asset::MaterialToonFlags::HasShadeColor;
            }
            if (Hint.ShadeMultiplyTextureIndex >= 0 &&
                std::cmp_less(Hint.ShadeMultiplyTextureIndex, Gltf.textures.size())) {
                core::Uuid ShadeTextureHash{};
                if (CookSingleTextureSlot(
                        static_cast<usize>(Hint.ShadeMultiplyTextureIndex),
                        TextureSemantic::BaseColorSrgb,
                        "shade",
                        MaterialData.CustomTexturePath,
                        ShadeTextureHash
                    )) {
                    MaterialData.Description.CustomTextureHash = {ShadeTextureHash.High, ShadeTextureHash.Low};
                }
            }
        }
        if (Hint.OverrideAlphaMode) {
            MaterialData.Description.AlphaMode = Hint.AlphaMode;
            MaterialData.Description.AlphaCutoff = Hint.AlphaCutoff;
        }
        if (Hint.OverrideDoubleSided) {
            MaterialData.Description.DoubleSided = Hint.DoubleSided ? 1u : 0u;
        }
    }

    if (SourceMaterial.pbrData.baseColorTexture.has_value()) {
        core::Uuid TextureHash{};
        if (CookSingleTextureSlot(
                SourceMaterial.pbrData.baseColorTexture->textureIndex,
                TextureSemantic::BaseColorSrgb,
                "albedo",
                MaterialData.AlbedoTexturePath,
                TextureHash
            )) {
            MaterialData.Description.AlbedoTextureHash = {TextureHash.High, TextureHash.Low};
        }
    }

    if (SourceMaterial.normalTexture.has_value()) {
        MaterialData.Description.NormalScale = SourceMaterial.normalTexture->scale;
        core::Uuid TextureHash{};
        if (CookSingleTextureSlot(
                SourceMaterial.normalTexture->textureIndex,
                TextureSemantic::NormalMapLinear,
                "normal",
                MaterialData.NormalTexturePath,
                TextureHash
            )) {
            MaterialData.Description.NormalTextureHash = {TextureHash.High, TextureHash.Low};
        }
    }

    if (SourceMaterial.emissiveTexture.has_value()) {
        core::Uuid TextureHash{};
        if (CookSingleTextureSlot(
                SourceMaterial.emissiveTexture->textureIndex,
                TextureSemantic::EmissiveSrgb,
                "emissive",
                MaterialData.EmissiveTexturePath,
                TextureHash
            )) {
            MaterialData.Description.EmissiveTextureHash = {TextureHash.High, TextureHash.Low};
        }
    }

    if (SourceMaterial.occlusionTexture) {
        MaterialData.Description.OcclusionStrength = SourceMaterial.occlusionTexture->strength;
    }

    // Toon part role: VRM / glTF material-name inference first, then explicit sidecar overrides.
    const std::string_view SourceMaterialName(SourceMaterial.name.data(), SourceMaterial.name.size());
    MaterialData.SourceName = std::string(SourceMaterialName);
    if (MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon) {
        MaterialData.Description.PartRole = InferMaterialPartRole(SourceMaterialName);
        const std::string LowerMaterialName = ToLowerAscii(SourceMaterialName);
        if (MaterialData.Description.PartRole == asset::MaterialPartRole::Eye &&
            (LowerMaterialName.find("iris") != std::string::npos ||
             LowerMaterialName.find("pupil") != std::string::npos)) {
            MaterialData.Description.ToonFlags |= asset::MaterialToonFlags::EyeParallax;
        }
    }
    ApplySidecarMaterialOverrides(SourceMaterialName, MaterialData);

    // Combine Occlusion + MetallicRoughness into unified linear ORM texture when either exists. The sidecar
    // has set the final normal scale and roughness factor by now.
    const bool HasMr = SourceMaterial.pbrData.metallicRoughnessTexture.has_value();
    const bool HasOcclusion = static_cast<bool>(SourceMaterial.occlusionTexture);
    if (HasMr || HasOcclusion) {
        const DecodedImageRgba* MrImage = nullptr;
        if (HasMr) {
            MrImage = TryGetDecodedGltfTextureImage(SourceMaterial.pbrData.metallicRoughnessTexture->textureIndex);
        }
        const DecodedImageRgba* OcclusionImage =
            HasOcclusion ? TryGetDecodedGltfTextureImage(SourceMaterial.occlusionTexture->textureIndex) : nullptr;
        if (MrImage != nullptr || OcclusionImage != nullptr) {
            const DecodedImageRgba CombinedOrm = CombineOrmImages(OcclusionImage, MrImage);
            const std::string OrmLogical = std::format("{}/orm_mat_{}", Prefix, MaterialIndex);
            const DecodedImageRgba* NormalImage = SourceMaterial.normalTexture.has_value()
                ? TryGetDecodedGltfTextureImage(SourceMaterial.normalTexture->textureIndex)
                : nullptr;
            std::optional<OrmNormalMap> NormalMap;
            if (NormalImage != nullptr) {
                NormalMap.emplace(
                    *NormalImage,
                    MaterialData.Description.NormalScale,
                    MaterialData.Description.RoughnessFactor
                );
            }
            const core::Result<CookedTexture> OrmResult = CookOrmTexture(
                CombinedOrm,
                NormalMap,
                core::Uuid::FromName(OrmLogical),
                Options.GenerateMipmaps,
                Options.CompressTextures
            );
            if (OrmResult) {
                if (core::Result<void> Step = SaveCookedContainer(
                        OrmLogical,
                        asset::AssetKind::Texture,
                        OrmResult->ContentHash,
                        OrmResult->ContainerBytes
                    );
                    !Step) {
                    return Step;
                }
                ++Summary.TexturesCooked;
                MaterialData.OrmTexturePath = OrmLogical;
                MaterialData.Description.OrmTextureHash = {OrmResult->ContentHash.High, OrmResult->ContentHash.Low};
            }
        }
    }

    const core::Result<CookedMaterial> MaterialResult =
        CookMaterialData(MaterialData, core::Uuid::FromName(MaterialData.LogicalPath));
    if (!MaterialResult) {
        return core::Fail(MaterialResult.error());
    }
    if (core::Result<void> Step = SaveCookedContainer(
            MaterialData.LogicalPath,
            asset::AssetKind::Material,
            MaterialResult->ContentHash,
            MaterialResult->ContainerBytes
        );
        !Step) {
        return Step;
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
