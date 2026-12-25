#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "GltfCookJob.h"
#include "plana/asset/MaterialRule.h"
#include "plana/cooker/CookSidecar.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/HairShadeCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

namespace {

// The bytes of a glTF data source that is in memory; empty for one that is not.
[[nodiscard]] std::span<const std::byte> LoadedBytes(const fastgltf::DataSource& Source) {
    return std::visit(
        [](const auto& Data) -> std::span<const std::byte> {
            if constexpr (requires { Data.bytes.data(); }) {
                return {reinterpret_cast<const std::byte*>(Data.bytes.data()), Data.bytes.size()};
            } else {
                return {};
            }
        },
        Source
    );
}

[[nodiscard]] core::Result<std::vector<u8>> CopyImageBytes(std::span<const std::byte> Bytes) {
    if (Bytes.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "it holds no data");
    }
    std::vector<u8> Copied(Bytes.size());
    std::memcpy(Copied.data(), Bytes.data(), Bytes.size());
    return Copied;
}

[[nodiscard]] core::Result<std::vector<u8>> ReadBufferView(const fastgltf::Asset& Gltf, usize ViewIndex) {
    if (ViewIndex >= Gltf.bufferViews.size() || Gltf.bufferViews[ViewIndex].bufferIndex >= Gltf.buffers.size()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("buffer view {} does not exist", ViewIndex));
    }
    const fastgltf::BufferView& View = Gltf.bufferViews[ViewIndex];
    const std::span<const std::byte> Buffer = LoadedBytes(Gltf.buffers[View.bufferIndex].data);
    if (View.byteOffset > Buffer.size() || View.byteLength > Buffer.size() - View.byteOffset) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("buffer view {} reaches past the end of its buffer", ViewIndex)
        );
    }
    return CopyImageBytes(Buffer.subspan(View.byteOffset, View.byteLength));
}

// Only files in or below the model's folder are read.
[[nodiscard]] core::Result<std::vector<u8>> ReadImageFile(
    const std::filesystem::path& ModelDirectory,
    const std::filesystem::path& RelativeFile
) {
    const bool LeavesFolder =
        RelativeFile.has_root_path() || std::ranges::any_of(RelativeFile, [](const std::filesystem::path& Part) {
            return Part == "..";
        });
    if (RelativeFile.empty() || LeavesFolder) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("'{}' is not a file in the model's folder", PathToUtf8(RelativeFile))
        );
    }
    return platform::ReadFileBytes(ModelDirectory / RelativeFile);
}

[[nodiscard]] core::Result<std::vector<u8>> ReadEncodedImage(
    const fastgltf::Asset& Gltf,
    usize ImageIndex,
    const std::filesystem::path& ModelDirectory
) {
    if (ImageIndex >= Gltf.images.size()) {
        return core::Fail(core::ErrorCode::InvalidData, "it does not exist");
    }
    const fastgltf::DataSource& Source = Gltf.images[ImageIndex].data;
    if (const auto* const View = std::get_if<fastgltf::sources::BufferView>(&Source)) {
        return ReadBufferView(Gltf, View->bufferViewIndex);
    }
    if (const auto* const Uri = std::get_if<fastgltf::sources::URI>(&Source)) {
        return ReadImageFile(ModelDirectory, Uri->uri->fspath());
    }
    return CopyImageBytes(LoadedBytes(Source));
}

// A material whose lowercase name holds one of the words gets the role; the first row that fits wins.
struct PartRoleWords {
    asset::MaterialPartRole Role = asset::MaterialPartRole::None;
    std::vector<std::string_view> Words;
};

const std::vector<PartRoleWords>& PartRolesByName() {
    using Role = asset::MaterialPartRole;
    static const std::vector<PartRoleWords> Rows{
        // Eyebrow / eyelash / eyeline overlays are tested before the generic eye & face keywords.
        {.Role = Role::Brow, .Words = {"brow", "lash", "eyeline"}},
        {.Role = Role::Eye, .Words = {"_eye", "eye_", "iris", "pupil", "sclera"}},
        {.Role = Role::Hair, .Words = {"hair", "bangs", "ponytail"}},
        // VRoid: `F00_000_00_Face_00_SKIN` is the face skin, `F00_000_00_FaceMouth_00_FACE` the mouth interior.
        {.Role = Role::Skin, .Words = {"mouth", "teeth", "tongue"}},
        {.Role = Role::Face, .Words = {"face", "head"}},
        {.Role = Role::Skin, .Words = {"skin", "body"}},
        {.Role = Role::Metal, .Words = {"metal", "armor", "buckle", "zipper"}},
        {.Role = Role::Cloth, .Words = {"cloth", "tops", "bottoms", "shoes", "onepiece", "accessory"}},
    };
    return Rows;
}

}  // namespace

asset::MaterialPartRole InferMaterialPartRole(std::string_view MaterialName) {
    const std::string Name = ToLowerAscii(MaterialName);
    if (Name == "eye") {
        return asset::MaterialPartRole::Eye;
    }
    for (const PartRoleWords& Row : PartRolesByName()) {
        const bool Fits = std::ranges::any_of(Row.Words, [&Name](std::string_view Word) {
            return Name.contains(Word);
        });
        if (Fits) {
            return Row.Role;
        }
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

void MaterialTextureSlot::Set(const std::pair<std::string, core::Uuid>& Cooked) {
    LogicalPath = Cooked.first;
    Hash = {Cooked.second.High, Cooked.second.Low};
}

namespace {

[[nodiscard]] std::string DescribeImage(const core::Json& RawGltf, usize ImageIndex) {
    const std::string Uri = RawGltf["images"][ImageIndex].StringOr("uri");
    const bool InsideTheFile = Uri.empty() || Uri.starts_with("data:");
    return InsideTheFile ? std::format("image {}", ImageIndex) : std::format("image '{}'", Uri);
}

}  // namespace

core::Result<const DecodedImageRgba*> GltfCookJob::DecodeGltfTextureImage(usize GltfTextureIndex) {
    if (GltfTextureIndex >= Gltf.textures.size()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("texture {} is named, but the file has {}", GltfTextureIndex, Gltf.textures.size())
        );
    }
    if (!Gltf.textures[GltfTextureIndex].imageIndex.has_value()) {
        PLANA_LOG_WARN(
            "Texture {} of '{}' is left out: it has no PNG or JPEG image, only one that an extension adds",
            GltfTextureIndex,
            Prefix
        );
        return nullptr;
    }
    const usize ImageIndex = *Gltf.textures[GltfTextureIndex].imageIndex;
    if (const auto Found = DecodedImages.find(ImageIndex); Found != DecodedImages.end()) {
        return &Found->second;
    }
    core::Result<std::vector<u8>> Encoded = ReadEncodedImage(Gltf, ImageIndex, BaseDirectory);
    if (!Encoded) {
        return core::Fail(std::move(Encoded).error().WithContext(DescribeImage(RawGltfJson, ImageIndex)));
    }
    core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(*Encoded);
    if (!Decoded) {
        return core::Fail(std::move(Decoded).error().WithContext(DescribeImage(RawGltfJson, ImageIndex)));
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

core::Result<void> GltfCookJob::CookGltfTexture(
    usize GltfTextureIndex,
    TextureSemantic Semantic,
    std::string_view RoleSuffix,
    MaterialTextureSlot OutSlot
) {
    const auto Key = std::make_pair(GltfTextureIndex, static_cast<u8>(Semantic));
    auto Cooked = CookedTextureCache.find(Key);
    if (Cooked == CookedTextureCache.end()) {
        const core::Result<const DecodedImageRgba*> Image = DecodeGltfTextureImage(GltfTextureIndex);
        if (!Image) {
            return core::Fail(Image.error().WithContext(std::format("{} texture", RoleSuffix)));
        }
        if (*Image == nullptr) {
            return {};
        }
        const std::string LogicalPath = std::format("{}/tex_{}_{}", Prefix, GltfTextureIndex, RoleSuffix);
        const core::Result<core::Uuid> Hash =
            CookAndSaveTexture(**Image, Semantic, LogicalPath, Options.GenerateMipmaps);
        if (!Hash) {
            return core::Fail(Hash.error().WithContext(std::format("{} texture", RoleSuffix)));
        }
        Cooked = CookedTextureCache.emplace(Key, std::make_pair(LogicalPath, *Hash)).first;
    }
    OutSlot.Set(Cooked->second);
    return {};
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

core::Result<void> GltfCookJob::CookSidecarTexture(
    const std::string& RelativeFile,
    TextureSemantic Semantic,
    bool AllowMipmaps,
    MaterialTextureSlot OutSlot
) {
    const auto Key = std::make_pair(RelativeFile, static_cast<u8>(Semantic));
    auto Cooked = CookedSidecarTextureCache.find(Key);
    if (Cooked == CookedSidecarTextureCache.end()) {
        const core::Result<DecodedImageRgba> Image = DecodeImageFile((BaseDirectory / RelativeFile).generic_string());
        if (!Image) {
            return core::Fail(Image.error().WithContext(std::format("sidecar texture '{}'", RelativeFile)));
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
            return core::Fail(Hash.error().WithContext(std::format("sidecar texture '{}'", RelativeFile)));
        }
        Cooked = CookedSidecarTextureCache.emplace(Key, std::make_pair(LogicalPath, *Hash)).first;
    }
    OutSlot.Set(Cooked->second);
    return {};
}

core::Result<void> GltfCookJob::CookDrawnMap(
    const core::Result<DecodedImageRgba>& Map,
    std::string_view Name,
    usize MaterialIndex,
    MaterialTextureSlot OutSlot
) {
    const std::string LogicalPath = std::format("{}/tex_{}_{}", Prefix, Name, MaterialIndex);
    const core::Result<core::Uuid> Hash =
        Map ? CookAndSaveTexture(*Map, TextureSemantic::LinearData, LogicalPath, false) : core::Fail(Map.error());
    if (!Hash) {
        return core::Fail(Hash.error().WithContext(std::string(Name)));
    }
    OutSlot.Set({LogicalPath, *Hash});
    return {};
}

core::Result<void> GltfCookJob::ApplySidecarMaterialOverrides(
    usize MaterialIndex,
    asset::MaterialAssetData& MaterialData
) {
    const std::string_view MaterialName = MaterialData.SourceName;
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
            return core::Fail(std::move(Patched).error().WithContext("sidecar rule"));
        }
        MaterialData.Description = *Patched;
        asset::MaterialBinaryDescription& Description = MaterialData.Description;
        struct RuleTexture {
            const std::string& File;
            TextureSemantic Semantic;
            bool AllowMipmaps;
            MaterialTextureSlot Slot;
        };
        const std::array<RuleTexture, 5> Textures{{
            {.File = Rule.FaceSdf,
             .Semantic = TextureSemantic::LinearData,
             .AllowMipmaps = false,
             .Slot = {.LogicalPath = MaterialData.FaceSdfTexturePath, .Hash = Description.FaceSdfTextureHash}},
            {.File = Rule.Ramp,
             .Semantic = TextureSemantic::BaseColorSrgb,
             .AllowMipmaps = false,
             .Slot = {.LogicalPath = MaterialData.RampTexturePath, .Hash = Description.RampTextureHash}},
            {.File = Rule.MatCap,
             .Semantic = TextureSemantic::BaseColorSrgb,
             .AllowMipmaps = false,
             .Slot = {.LogicalPath = MaterialData.MatCapTexturePath, .Hash = Description.MatCapTextureHash}},
            {.File = Rule.DetailNormal,
             .Semantic = TextureSemantic::NormalMapLinear,
             .AllowMipmaps = true,
             .Slot =
                 {.LogicalPath = MaterialData.DetailNormalTexturePath, .Hash = Description.DetailNormalTextureHash}},
            {.File = Rule.ToonControl,
             .Semantic = TextureSemantic::LinearData,
             .AllowMipmaps = true,
             .Slot = {.LogicalPath = MaterialData.ToonControlTexturePath, .Hash = Description.ToonControlTextureHash}},
        }};
        for (const RuleTexture& Texture : Textures) {
            if (Texture.File.empty()) {
                continue;
            }
            if (core::Result<void> Cooked =
                    CookSidecarTexture(Texture.File, Texture.Semantic, Texture.AllowMipmaps, Texture.Slot);
                !Cooked) {
                return Cooked;
            }
        }
        if (const std::optional<FaceShadeLandmarks>& Landmarks = Rule.FaceShade) {
            const MaterialTextureSlot Slot{
                .LogicalPath = MaterialData.FaceSdfTexturePath,
                .Hash = Description.FaceSdfTextureHash,
            };
            const auto Map = DrawFaceShade(*Landmarks, ReadTriangles(MaterialIndex));
            if (core::Result<void> Cooked = CookDrawnMap(Map, "face_shade", MaterialIndex, Slot); !Cooked) {
                return Cooked;
            }
        }
        if (const std::optional<u32>& Locks = Rule.HairShadeLocks) {
            const MaterialTextureSlot Slot{
                .LogicalPath = MaterialData.ToonControlTexturePath,
                .Hash = Description.ToonControlTextureHash,
            };
            const auto Map = DrawHairShade(*Locks, ReadTriangles(MaterialIndex));
            if (core::Result<void> Cooked = CookDrawnMap(Map, "hair_shade", MaterialIndex, Slot); !Cooked) {
                return Cooked;
            }
        }
    }
    return {};
}

core::Result<void> GltfCookJob::CookMaterials() {
    CookedMaterials.reserve(std::max<usize>(1u, Gltf.materials.size()));
    for (usize MaterialIndex = 0; MaterialIndex < Gltf.materials.size(); ++MaterialIndex) {
        if (core::Result<void> Step = CookMaterial(MaterialIndex); !Step) {
            return core::Fail(
                std::move(Step).error().WithContext(
                    std::format("material {} ('{}')", MaterialIndex, Gltf.materials[MaterialIndex].name)
                )
            );
        }
    }
    if (CookedMaterials.empty()) {
        core::Result<std::string> FallbackMaterial = EnsureDefaultMaterialPath();
        if (!FallbackMaterial) {
            return core::Fail(std::move(FallbackMaterial).error());
        }
        CookedMaterials.push_back({.LogicalPath = *std::move(FallbackMaterial)});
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
    Out.EmissiveNits = {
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
core::Result<void> GltfCookJob::ApplyVrmMaterialHint(
    const VrmMaterialHint& Hint,
    asset::MaterialAssetData& MaterialData
) {
    asset::MaterialBinaryDescription& Material = MaterialData.Description;
    if (Hint.IsMToon) {
        Material.ShadingModel = asset::ShadingModelId::Toon;
        Material.CustomParams = {Hint.ShadingShift, Hint.ShadingToony, Hint.ShadeLuminance, 0.0f};
        if (Hint.HasShadeColor) {
            Material.ShadeColorFactor = {Hint.ShadeColor[0], Hint.ShadeColor[1], Hint.ShadeColor[2], 1.0f};
            Material.ToonFlags |= asset::MaterialToonFlags::HasShadeColor;
        }
        if (Hint.ShadeMultiplyTextureIndex >= 0) {
            if (core::Result<void> Cooked = CookGltfTexture(
                    static_cast<usize>(Hint.ShadeMultiplyTextureIndex),
                    TextureSemantic::BaseColorSrgb,
                    "shade",
                    {.LogicalPath = MaterialData.CustomTexturePath, .Hash = Material.CustomTextureHash}
                );
                !Cooked) {
                return Cooked;
            }
        }
    }
    if (Hint.OverrideAlphaMode) {
        Material.AlphaMode = Hint.AlphaMode;
        Material.AlphaCutoff = Hint.AlphaCutoff;
    }
    if (Hint.OverrideDoubleSided) {
        Material.DoubleSided = Hint.DoubleSided ? 1u : 0u;
    }
    return {};
}

core::Result<void> GltfCookJob::CookOrmTexture(
    const fastgltf::Material& SourceMaterial,
    usize MaterialIndex,
    asset::MaterialAssetData& MaterialData
) {
    const auto& MetallicRoughness = SourceMaterial.pbrData.metallicRoughnessTexture;
    const auto& Occlusion = SourceMaterial.occlusionTexture;
    const core::Result<const DecodedImageRgba*> MetallicRoughnessImage =
        MetallicRoughness.has_value() ? DecodeGltfTextureImage(MetallicRoughness->textureIndex) : nullptr;
    if (!MetallicRoughnessImage) {
        return core::Fail(MetallicRoughnessImage.error().WithContext("metallic roughness texture"));
    }
    const core::Result<const DecodedImageRgba*> OcclusionImage =
        Occlusion.has_value() ? DecodeGltfTextureImage(Occlusion->textureIndex) : nullptr;
    if (!OcclusionImage) {
        return core::Fail(OcclusionImage.error().WithContext("occlusion texture"));
    }
    if (*MetallicRoughnessImage == nullptr && *OcclusionImage == nullptr) {
        return {};
    }
    const std::string LogicalPath = std::format("{}/orm_mat_{}", Prefix, MaterialIndex);
    const core::Result<core::Uuid> Hash = CookAndSaveTexture(
        CombineOrmImages(*OcclusionImage, *MetallicRoughnessImage),
        TextureSemantic::LinearData,
        LogicalPath,
        Options.GenerateMipmaps
    );
    if (!Hash) {
        return core::Fail(Hash.error().WithContext("occlusion, roughness and metallic texture"));
    }
    MaterialTextureSlot{.LogicalPath = MaterialData.OrmTexturePath, .Hash = MaterialData.Description.OrmTextureHash}
        .Set({LogicalPath, *Hash});
    return {};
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
        if (core::Result<void> Hinted = ApplyVrmMaterialHint(VrmMeta.MaterialHints[MaterialIndex], MaterialData);
            !Hinted) {
            return Hinted;
        }
    }

    if (const auto& BaseColor = SourceMaterial.pbrData.baseColorTexture; BaseColor.has_value()) {
        if (core::Result<void> Cooked = CookGltfTexture(
                BaseColor->textureIndex,
                TextureSemantic::BaseColorSrgb,
                "albedo",
                {.LogicalPath = MaterialData.AlbedoTexturePath, .Hash = MaterialData.Description.AlbedoTextureHash}
            );
            !Cooked) {
            return Cooked;
        }
    }
    if (const auto& Normal = SourceMaterial.normalTexture; Normal.has_value()) {
        if (core::Result<void> Cooked = CookGltfTexture(
                Normal->textureIndex,
                TextureSemantic::NormalMapLinear,
                "normal",
                {.LogicalPath = MaterialData.NormalTexturePath, .Hash = MaterialData.Description.NormalTextureHash}
            );
            !Cooked) {
            return Cooked;
        }
    }
    if (const auto& Emissive = SourceMaterial.emissiveTexture; Emissive.has_value()) {
        if (core::Result<void> Cooked = CookGltfTexture(
                Emissive->textureIndex,
                TextureSemantic::EmissiveSrgb,
                "emissive",
                {.LogicalPath = MaterialData.EmissiveTexturePath, .Hash = MaterialData.Description.EmissiveTextureHash}
            );
            !Cooked) {
            return Cooked;
        }
    }
    if (core::Result<void> Orm = CookOrmTexture(SourceMaterial, MaterialIndex, MaterialData); !Orm) {
        return Orm;
    }

    if (MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon) {
        SetToonPartRole(MaterialData.SourceName, MaterialData.Description);
    }
    if (core::Result<void> Overridden = ApplySidecarMaterialOverrides(MaterialIndex, MaterialData); !Overridden) {
        return Overridden;
    }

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
    CookedMaterials.push_back({
        .LogicalPath = MaterialData.LogicalPath,
        .IsToon = MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon,
        .IsIris = (MaterialData.Description.ToonFlags & asset::MaterialToonFlags::EyeParallax) != 0u,
    });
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
