#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "GltfBufferData.h"
#include "GltfCookJob.h"
#include "plana/asset/MaterialRule.h"
#include "plana/cooker/CookSidecar.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/HairShadeCooker.h"
#include "plana/cooker/ParallelFor.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/AsciiText.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

namespace {

[[nodiscard]] core::Result<std::vector<u8>> CopyImageBytes(std::span<const std::byte> Bytes) {
    if (Bytes.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "it holds no data");
    }
    std::vector<u8> Copied(Bytes.size());
    std::memcpy(Copied.data(), Bytes.data(), Bytes.size());
    return Copied;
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
        const core::Result<std::span<const std::byte>> Bytes = FindViewBytes(Gltf, View->bufferViewIndex);
        return Bytes ? CopyImageBytes(*Bytes) : core::Fail(Bytes.error());
    }
    if (const auto* const Uri = std::get_if<fastgltf::sources::URI>(&Source)) {
        return ReadImageFile(ModelDirectory, Uri->uri->fspath());
    }
    return CopyImageBytes(LoadedBytes(Source));
}

// A material with one of the words in its name gets the role; the first row that fits wins.
struct PartRoleWords {
    asset::MaterialPartRole Role = asset::MaterialPartRole::None;
    std::vector<std::string_view> Words;
};

const std::vector<PartRoleWords>& PartRolesByName() {
    using Role = asset::MaterialPartRole;
    static const std::vector<PartRoleWords> Rows{
        // Eyebrow / eyelash / eyeline overlays are tested before the generic eye & face keywords.
        {.Role = Role::Brow,
         .Words =
             {"brow", "brows", "eyebrow", "eyebrows", "lash", "lashes", "eyelash", "eyelashes", "eyeline", "eyeliner"}},
        {.Role = Role::Eye, .Words = {"eye", "eyes", "iris", "pupil", "sclera"}},
        {.Role = Role::Hair, .Words = {"hair", "bangs", "ponytail"}},
        // VRoid: `F00_000_00_Face_00_SKIN` is the face skin, `F00_000_00_FaceMouth_00_FACE` the mouth interior.
        {.Role = Role::Skin, .Words = {"mouth", "teeth", "tongue"}},
        {.Role = Role::Face, .Words = {"face", "head"}},
        {.Role = Role::Skin, .Words = {"skin", "body"}},
        {.Role = Role::Metal, .Words = {"metal", "armor", "buckle", "zipper"}},
        {.Role = Role::Cloth,
         .Words = {"cloth", "clothes", "clothing", "tops", "bottoms", "shoes", "onepiece", "accessory"}},
    };
    return Rows;
}

// The lowercase words of a name such as F00_FaceMouth_01 or eyebrow012: runs of letters, and parts in camel case.
[[nodiscard]] std::set<std::string, std::less<>> WordsOfName(std::string_view Name) {
    std::set<std::string, std::less<>> Words;
    std::string Word;
    char Before = '\0';
    for (const char Character : Name) {
        const bool IsUpper = core::IsAsciiUpper(Character);
        const bool IsLetter = IsUpper || core::IsAsciiLower(Character);
        if (!IsLetter || (IsUpper && core::IsAsciiLower(Before))) {
            Words.insert(std::exchange(Word, {}));
        }
        if (IsLetter) {
            Word += core::ToLowerAscii(Character);
        }
        Before = Character;
    }
    Words.insert(Word);
    return Words;
}

}  // namespace

asset::MaterialPartRole InferMaterialPartRole(std::string_view MaterialName) {
    const auto Words = WordsOfName(MaterialName);
    for (const PartRoleWords& Row : PartRolesByName()) {
        const bool Fits = std::ranges::any_of(Row.Words, [&Words](std::string_view Word) {
            return Words.contains(Word);
        });
        if (Fits) {
            return Row.Role;
        }
    }
    return asset::MaterialPartRole::None;
}

core::Result<CookedMaterial> CookMaterialData(const asset::MaterialAssetData& Material, const core::Uuid& SourceHash) {
    CookedMaterial Result{};

    core::Json Textures = core::Json::MakeObject();
    for (const asset::MaterialTextureSlot Slot : core::EnumValues<asset::MaterialTextureSlot>) {
        if (const std::string& Path = Material.TexturePaths[Slot]; !Path.empty()) {
            Textures[asset::GetMaterialTextureSlotName(Slot)] = Path;
        }
    }
    core::Json MetaJson{
        {"SourceName", Material.SourceName},
        {"Textures", std::move(Textures)},
    };
    if (!Material.CustomShaderPath.empty()) {
        MetaJson["CustomShaderPath"] = Material.CustomShaderPath;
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

namespace {

[[nodiscard]] std::string DescribeImage(const core::Json& RawGltf, usize ImageIndex) {
    const std::string Uri = RawGltf["images"][ImageIndex].StringOr("uri");
    const bool InsideTheFile = Uri.empty() || Uri.starts_with("data:");
    return InsideTheFile ? std::format("image {}", ImageIndex) : std::format("image '{}'", Uri);
}

}  // namespace

core::Result<std::optional<usize>> GltfCookJob::FindTextureImage(usize GltfTextureIndex) const {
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
        return std::nullopt;
    }
    return *Gltf.textures[GltfTextureIndex].imageIndex;
}

core::Result<DecodedImageRgba> GltfCookJob::DecodeGltfImage(usize ImageIndex) const {
    const core::Result<std::vector<u8>> Encoded = ReadEncodedImage(Gltf, ImageIndex, BaseDirectory);
    if (!Encoded) {
        return core::Fail(Encoded.error().WithContext(DescribeImage(RawGltfJson, ImageIndex)));
    }
    core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(*Encoded);
    if (!Decoded) {
        return core::Fail(std::move(Decoded).error().WithContext(DescribeImage(RawGltfJson, ImageIndex)));
    }
    return Decoded;
}

core::Result<std::optional<usize>> GltfCookJob::RequestImage(usize GltfTextureIndex, std::string_view Role) {
    core::Result<std::optional<usize>> Image = FindTextureImage(GltfTextureIndex);
    if (!Image) {
        return core::Fail(Image.error().WithContext(std::format("{} texture", Role)));
    }
    if (Image->has_value()) {
        RequestedImages.emplace(**Image, std::format("{}: {} texture", MaterialBeingRead, Role));
    }
    return Image;
}

std::string GltfCookJob::AddTextureRequest(TextureRequest Request, std::string_view What) {
    Request.ErrorContext = std::format("{}: {}", MaterialBeingRead, What);
    TextureRequests.push_back(std::move(Request));
    return TextureRequests.back().LogicalPath;
}

core::Result<void> GltfCookJob::RequestGltfTexture(
    usize GltfTextureIndex,
    TextureSemantic Semantic,
    std::string_view RoleSuffix,
    std::string& OutLogicalPath
) {
    const auto Key = std::make_pair(GltfTextureIndex, static_cast<u8>(Semantic));
    auto Requested = RequestedGltfTextures.find(Key);
    if (Requested == RequestedGltfTextures.end()) {
        const core::Result<std::optional<usize>> Image = RequestImage(GltfTextureIndex, RoleSuffix);
        if (!Image) {
            return core::Fail(Image.error());
        }
        if (!Image->has_value()) {
            return {};
        }
        std::string LogicalPath = AddTextureRequest(
            {
                .LogicalPath = std::format("{}/tex_{}_{}", Prefix, GltfTextureIndex, RoleSuffix),
                .Semantic = Semantic,
                .GenerateMipmaps = Options.GenerateMipmaps,
                .Image = *Image,
            },
            std::format("{} texture", RoleSuffix)
        );
        Requested = RequestedGltfTextures.emplace(Key, std::move(LogicalPath)).first;
    }
    OutLogicalPath = Requested->second;
    return {};
}

core::Result<void> GltfCookJob::DecodeRequestedImages() {
    struct DecodeTask {
        usize ImageIndex = 0;
        const std::string* ErrorContext = nullptr;
        core::Result<DecodedImageRgba> Decoded;
    };
    std::vector<DecodeTask> Tasks;
    Tasks.reserve(RequestedImages.size());
    for (const auto& [ImageIndex, ErrorContext] : RequestedImages) {
        Tasks.push_back({.ImageIndex = ImageIndex, .ErrorContext = &ErrorContext, .Decoded = DecodedImageRgba{}});
    }
    ParallelFor(Tasks.size(), [&](usize Index) {
        Tasks[Index].Decoded = DecodeGltfImage(Tasks[Index].ImageIndex);
    });
    for (DecodeTask& Task : Tasks) {
        if (!Task.Decoded) {
            return core::Fail(std::move(Task.Decoded).error().WithContext(*Task.ErrorContext));
        }
        DecodedImages.emplace(Task.ImageIndex, std::move(Task.Decoded).value());
    }
    return {};
}

core::Result<const DecodedImageRgba*> GltfCookJob::FindDecodedImage(usize GltfTextureIndex) const {
    const core::Result<std::optional<usize>> Image = FindTextureImage(GltfTextureIndex);
    if (!Image) {
        return core::Fail(Image.error());
    }
    return Image->has_value() ? &DecodedImages.at(**Image) : nullptr;
}

core::Result<WrittenCook> GltfCookJob::CookRequestedTexture(const TextureRequest& Request) const {
    const auto FindImage = [this](const std::optional<usize>& Image) {
        return Image.has_value() ? &DecodedImages.at(*Image) : nullptr;
    };
    DecodedImageRgba OwnImage;
    const DecodedImageRgba* Image = &OwnImage;
    if (!Request.SidecarFile.empty()) {
        core::Result<DecodedImageRgba> Decoded = DecodeImageFile(Request.SidecarFile);
        if (!Decoded) {
            return core::Fail(std::move(Decoded).error());
        }
        OwnImage = std::move(Decoded).value();
    } else if (Request.IsOrm) {
        OwnImage = CombineOrmImages(FindImage(Request.OcclusionImage), FindImage(Request.Image));
    } else if (!Request.DrawnMap.PixelsRgba8.empty()) {
        Image = &Request.DrawnMap;
    } else {
        Image = FindImage(Request.Image);
    }
    // No source hash: two textures of the same texels are one file, whichever is written first.
    const core::Result<CookedTexture> Cooked =
        CookDecodedTexture(*Image, Request.Semantic, core::Uuid{}, Request.GenerateMipmaps, Options.CompressTextures);
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }
    return WriteContainer(Cooked->ContentHash, Cooked->ContainerBytes);
}

core::Result<void> GltfCookJob::CookRequestedTextures() {
    std::vector<core::Result<WrittenCook>> Written(TextureRequests.size(), WrittenCook{});
    ParallelFor(TextureRequests.size(), [&](usize Index) {
        Written[Index] = CookRequestedTexture(TextureRequests[Index]);
    });
    for (usize Index = 0; Index < TextureRequests.size(); ++Index) {
        if (!Written[Index]) {
            return core::Fail(std::move(Written[Index]).error().WithContext(TextureRequests[Index].ErrorContext));
        }
        RecordArtifact(TextureRequests[Index].LogicalPath, asset::AssetKind::Texture, *Written[Index]);
        ++Summary.TexturesCooked;
    }
    return {};
}

core::Result<void> GltfCookJob::LoadCookSidecar() {
    const std::filesystem::path SidecarPath = SidecarPathOf(GltfPath);
    const core::Result<std::optional<std::string>> Text = ReadSidecarOf(GltfPath);
    if (!Text) {
        return core::Fail(Text.error());
    }
    if (!*Text) {
        return {};
    }
    Summary.CompanionFiles.push_back(PathToUtf8(SidecarPath));
    core::Result<CookSidecar> Parsed = ParseCookSidecar(**Text);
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

void GltfCookJob::RequestSidecarTexture(
    const std::string& RelativeFile,
    TextureSemantic Semantic,
    bool AllowMipmaps,
    std::string& OutLogicalPath
) {
    const auto Key = std::make_pair(RelativeFile, static_cast<u8>(Semantic));
    auto Requested = RequestedSidecarTextures.find(Key);
    if (Requested == RequestedSidecarTextures.end()) {
        const std::string File = (BaseDirectory / RelativeFile).generic_string();
        Summary.CompanionFiles.push_back(File);
        std::string FileStem = std::filesystem::path(RelativeFile).stem().generic_string();
        std::ranges::replace_if(
            FileStem,
            [](char Character) {
                return std::isalnum(static_cast<u8>(Character)) == 0;
            },
            '_'
        );
        std::string LogicalPath = AddTextureRequest(
            {
                .LogicalPath = std::format(
                    "{}/tex_side_{}_{:08x}_{}",
                    Prefix,
                    FileStem,
                    static_cast<u32>(core::Uuid::FromName(RelativeFile).High >> 32u),
                    static_cast<u32>(Semantic)
                ),
                .Semantic = Semantic,
                .GenerateMipmaps = Options.GenerateMipmaps && AllowMipmaps,
                .SidecarFile = File,
            },
            std::format("sidecar texture '{}'", RelativeFile)
        );
        Requested = RequestedSidecarTextures.emplace(Key, std::move(LogicalPath)).first;
    }
    OutLogicalPath = Requested->second;
}

core::Result<void> GltfCookJob::RequestDrawnMap(
    core::Result<DecodedImageRgba> Map,
    std::string_view Name,
    usize MaterialIndex,
    std::string& OutLogicalPath
) {
    if (!Map) {
        return core::Fail(std::move(Map).error().WithContext(std::string(Name)));
    }
    OutLogicalPath = AddTextureRequest(
        {
            .LogicalPath = std::format("{}/tex_{}_{}", Prefix, Name, MaterialIndex),
            .Semantic = TextureSemantic::LinearData,
            .GenerateMipmaps = false,
            .DrawnMap = std::move(Map).value(),
        },
        std::string(Name)
    );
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
        for (const SidecarTexture& Texture : SidecarTextures) {
            const auto File = Rule.TextureFiles.find(Texture.Slot);
            if (File == Rule.TextureFiles.end()) {
                continue;
            }
            RequestSidecarTexture(
                File->second,
                Texture.Semantic,
                Texture.AllowMipmaps,
                MaterialData.TexturePaths[Texture.Slot]
            );
        }
        if (const std::optional<FaceShadeLandmarks>& Landmarks = Rule.FaceShade) {
            std::string& Path = MaterialData.TexturePaths[asset::MaterialTextureSlot::FaceSdf];
            auto Map = DrawFaceShade(*Landmarks, ReadTriangles(MaterialIndex));
            if (core::Result<void> Cooked = RequestDrawnMap(std::move(Map), "face_shade", MaterialIndex, Path);
                !Cooked) {
                return Cooked;
            }
        }
        if (const std::optional<u32>& Locks = Rule.HairShadeLocks) {
            std::string& Path = MaterialData.TexturePaths[asset::MaterialTextureSlot::ToonControl];
            auto Map = DrawHairShade(*Locks, ReadTriangles(MaterialIndex));
            if (core::Result<void> Cooked = RequestDrawnMap(std::move(Map), "hair_shade", MaterialIndex, Path);
                !Cooked) {
                return Cooked;
            }
        }
    }
    return {};
}

core::Result<void> GltfCookJob::CookMaterials() {
    CookedMaterials.reserve(std::max<usize>(1u, Gltf.materials.size()));
    std::vector<asset::MaterialAssetData> Materials(Gltf.materials.size());
    for (usize MaterialIndex = 0; MaterialIndex < Materials.size(); ++MaterialIndex) {
        MaterialBeingRead = std::format("material {} ('{}')", MaterialIndex, Gltf.materials[MaterialIndex].name);
        if (core::Result<void> Read = ReadMaterial(MaterialIndex, Materials[MaterialIndex]); !Read) {
            return core::Fail(std::move(Read).error().WithContext(MaterialBeingRead));
        }
    }
    if (core::Result<void> Decoded = DecodeRequestedImages(); !Decoded) {
        return Decoded;
    }
    if (core::Result<void> Cooked = CookRequestedTextures(); !Cooked) {
        return Cooked;
    }
    for (const asset::MaterialAssetData& Material : Materials) {
        if (core::Result<void> Saved = SaveMaterial(Material); !Saved) {
            return core::Fail(std::move(Saved).error().WithContext(std::format("material '{}'", Material.SourceName)));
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
        Material.ShadingShift = Hint.ShadingShift;
        if (Hint.HasShadeColor) {
            Material.ShadeColorFactor = {Hint.ShadeColor[0], Hint.ShadeColor[1], Hint.ShadeColor[2], 1.0f};
            Material.ToonFlags |= asset::MaterialToonFlags::HasShadeColor;
        }
        if (Hint.ShadeMultiplyTextureIndex >= 0) {
            if (core::Result<void> Cooked = RequestGltfTexture(
                    static_cast<usize>(Hint.ShadeMultiplyTextureIndex),
                    TextureSemantic::BaseColorSrgb,
                    "shade",
                    MaterialData.TexturePaths[asset::MaterialTextureSlot::Custom]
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

core::Result<void> GltfCookJob::RequestOrmTexture(
    const fastgltf::Material& SourceMaterial,
    usize MaterialIndex,
    asset::MaterialAssetData& MaterialData
) {
    TextureRequest Request{
        .LogicalPath = std::format("{}/orm_mat_{}", Prefix, MaterialIndex),
        .Semantic = TextureSemantic::LinearData,
        .GenerateMipmaps = Options.GenerateMipmaps,
        .IsOrm = true,
    };
    if (const auto& MetallicRoughness = SourceMaterial.pbrData.metallicRoughnessTexture; MetallicRoughness) {
        const core::Result<std::optional<usize>> Image =
            RequestImage(MetallicRoughness->textureIndex, "metallic roughness");
        if (!Image) {
            return core::Fail(Image.error());
        }
        Request.Image = *Image;
    }
    if (const auto& Occlusion = SourceMaterial.occlusionTexture; Occlusion) {
        const core::Result<std::optional<usize>> Image = RequestImage(Occlusion->textureIndex, "occlusion");
        if (!Image) {
            return core::Fail(Image.error());
        }
        Request.OcclusionImage = *Image;
    }
    if (Request.Image.has_value() || Request.OcclusionImage.has_value()) {
        MaterialData.TexturePaths[asset::MaterialTextureSlot::Orm] =
            AddTextureRequest(std::move(Request), "occlusion, roughness and metallic texture");
    }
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

core::Result<void> GltfCookJob::ReadMaterial(usize MaterialIndex, asset::MaterialAssetData& MaterialData) {
    const fastgltf::Material& SourceMaterial = Gltf.materials[MaterialIndex];
    WarnAboutUvsNotApplied(SourceMaterial);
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
        if (core::Result<void> Cooked = RequestGltfTexture(
                BaseColor->textureIndex,
                TextureSemantic::BaseColorSrgb,
                "albedo",
                MaterialData.TexturePaths[asset::MaterialTextureSlot::Albedo]
            );
            !Cooked) {
            return Cooked;
        }
    }
    if (const auto& Normal = SourceMaterial.normalTexture; Normal.has_value()) {
        if (core::Result<void> Cooked = RequestGltfTexture(
                Normal->textureIndex,
                TextureSemantic::NormalMapLinear,
                "normal",
                MaterialData.TexturePaths[asset::MaterialTextureSlot::Normal]
            );
            !Cooked) {
            return Cooked;
        }
    }
    if (const auto& Emissive = SourceMaterial.emissiveTexture; Emissive.has_value()) {
        if (core::Result<void> Cooked = RequestGltfTexture(
                Emissive->textureIndex,
                TextureSemantic::EmissiveSrgb,
                "emissive",
                MaterialData.TexturePaths[asset::MaterialTextureSlot::Emissive]
            );
            !Cooked) {
            return Cooked;
        }
    }
    if (core::Result<void> Orm = RequestOrmTexture(SourceMaterial, MaterialIndex, MaterialData); !Orm) {
        return Orm;
    }

    if (MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon) {
        SetToonPartRole(MaterialData.SourceName, MaterialData.Description);
    }
    return ApplySidecarMaterialOverrides(MaterialIndex, MaterialData);
}

core::Result<void> GltfCookJob::SaveMaterial(const asset::MaterialAssetData& MaterialData) {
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
        .AlphaCutoff = MaterialData.Description.AlphaMode == asset::MaterialAlphaMode::Mask
            ? std::optional{MaterialData.Description.AlphaCutoff}
            : std::nullopt,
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
