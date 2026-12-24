#include <algorithm>
#include <array>
#include <map>
#include <utility>

#include "CookerFiles.h"
#include "FbxScene.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Log.h"

namespace plana::cooker {

namespace {

using EncodedImage = std::vector<u8>;

// The image a material map shows, or null. A layered or procedural texture shows its first image.
[[nodiscard]] const ufbx_texture* ImageOf(const ufbx_material_map& Map) {
    if (Map.texture == nullptr || !Map.texture_enabled) {
        return nullptr;
    }
    if (Map.texture->has_file) {
        return Map.texture;
    }
    return Map.texture->file_textures.count > 0 ? Map.texture->file_textures[0] : nullptr;
}

[[nodiscard]] bool ShowSameImage(const ufbx_texture* Left, const ufbx_texture* Right) {
    return Left != nullptr && Right != nullptr && Left->file_index == Right->file_index;
}

// Roughness and metalness come as two gray images; glTF wants them in the green and blue of one.
[[nodiscard]] EncodedImage EncodeRoughnessMetalTga(const DecodedImageRgba* Roughness, const DecodedImageRgba* Metal) {
    const u32 Width = std::max(Roughness != nullptr ? Roughness->Width : 1u, Metal != nullptr ? Metal->Width : 1u);
    const u32 Height = std::max(Roughness != nullptr ? Roughness->Height : 1u, Metal != nullptr ? Metal->Height : 1u);
    const auto Sample = [&](const DecodedImageRgba* Image, u32 X, u32 Y) -> u8 {
        if (Image == nullptr) {
            return 255u;
        }
        const usize Column = usize{X} * Image->Width / Width;
        const usize Row = usize{Y} * Image->Height / Height;
        return Image->PixelsRgba8[(Row * Image->Width + Column) * 4u];
    };
    constexpr u8 UncompressedColor = 2;
    constexpr u8 BitsPerPixel = 24;
    constexpr u8 TopRowFirst = 0x20;
    EncodedImage Tga{
        0,
        0,
        UncompressedColor,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        static_cast<u8>(Width & 0xFFu),
        static_cast<u8>(Width >> 8u),
        static_cast<u8>(Height & 0xFFu),
        static_cast<u8>(Height >> 8u),
        BitsPerPixel,
        TopRowFirst,
    };
    Tga.reserve(Tga.size() + usize{Width} * Height * 3u);
    for (u32 Y = 0; Y < Height; ++Y) {
        for (u32 X = 0; X < Width; ++X) {
            Tga.insert(Tga.end(), {Sample(Metal, X, Y), Sample(Roughness, X, Y), u8{255}});
        }
    }
    return Tga;
}

[[nodiscard]] std::string_view MimeTypeOf(std::span<const u8> Image) {
    const std::string_view Start = core::AsText(Image);
    if (Start.starts_with("\x89PNG")) {
        return "image/png";
    }
    return Start.starts_with("\xFF\xD8\xFF") ? "image/jpeg" : "application/octet-stream";
}

class MaterialWriter {
public:
    MaterialWriter(const ufbx_scene& InScene, const std::filesystem::path& InFbxFile, GlbWriter& InGlb)
        : Scene(InScene)
        , FbxFile(InFbxFile)
        , Glb(InGlb) {}

    void Write(const ufbx_material& Material) {
        const ufbx_material_pbr_maps& Pbr = Material.pbr;
        const ufbx_texture* const BaseImage = ImageOf(Pbr.base_color);
        core::Json Surface = WriteRoughnessMetal(Material);
        // A connected texture replaces the color beside it.
        std::array<f32, 4> BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
        if (const std::optional<u32> Texture = TextureFor(BaseImage)) {
            Surface["baseColorTexture"] = core::Json{{"index", *Texture}};
        } else if (Pbr.base_color.has_value) {
            const auto Strength = static_cast<f32>(Pbr.base_factor.has_value ? Pbr.base_factor.value_real : 1.0);
            BaseColor = {
                static_cast<f32>(Pbr.base_color.value_vec3.x) * Strength,
                static_cast<f32>(Pbr.base_color.value_vec3.y) * Strength,
                static_cast<f32>(Pbr.base_color.value_vec3.z) * Strength,
                1.0f
            };
        }

        core::Json Out{{"name", ToText(Material.name)}, {"doubleSided", Material.features.double_sided.enabled}};
        WriteOpacity(Material, BaseImage, BaseColor, Out);
        Surface["baseColorFactor"] = BaseColor;
        Out["pbrMetallicRoughness"] = std::move(Surface);
        WriteEmission(Pbr, Out);
        // 3ds Max writes a normal map as a bump map.
        const ufbx_texture* const NormalMap = ImageOf(Pbr.normal_map);
        if (const std::optional<u32> Normal =
                TextureFor(NormalMap != nullptr ? NormalMap : ImageOf(Material.fbx.bump))) {
            Out["normalTexture"] = core::Json{{"index", *Normal}};
        }
        if (const std::optional<u32> Occlusion = TextureFor(ImageOf(Pbr.ambient_occlusion))) {
            Out["occlusionTexture"] = core::Json{{"index", *Occlusion}};
        }
        Glb.Append("materials", std::move(Out));
    }

private:
    // FBX's older materials know transparency in ways that programs fill in differently, so only what is clear counts:
    // the base color's own alpha, or an opacity number of a physically based material.
    static void WriteOpacity(
        const ufbx_material& Material,
        const ufbx_texture* BaseImage,
        std::array<f32, 4>& BaseColor,
        core::Json& Out
    ) {
        const std::array Opacities = {
            ImageOf(Material.pbr.opacity),
            ImageOf(Material.fbx.transparency_color),
            ImageOf(Material.fbx.transparency_factor),
        };
        if (std::ranges::any_of(Opacities, [BaseImage](const ufbx_texture* Image) {
                return ShowSameImage(Image, BaseImage);
            })) {
            Out["alphaMode"] = "MASK";
            return;
        }
        if (std::ranges::any_of(Opacities, [](const ufbx_texture* Image) {
                return Image != nullptr;
            })) {
            PLANA_LOG_WARN(
                "Material '{}': its opacity image is not cooked; put it into the alpha of the base color image",
                ToText(Material.name)
            );
            return;
        }
        if (Material.pbr.opacity.has_value && Material.pbr.opacity.value_real < 1.0) {
            BaseColor[3] = static_cast<f32>(Material.pbr.opacity.value_real);
            Out["alphaMode"] = "BLEND";
        }
    }

    void WriteEmission(const ufbx_material_pbr_maps& Pbr, core::Json& Out) {
        const std::optional<u32> Texture = TextureFor(ImageOf(Pbr.emission_color));
        ufbx_vec3 Color = Pbr.emission_color.has_value ? Pbr.emission_color.value_vec3 : ufbx_zero_vec3;
        if (Texture.has_value()) {
            Color = ufbx_vec3{1.0, 1.0, 1.0};
            Out["emissiveTexture"] = core::Json{{"index", *Texture}};
        }
        const f64 Factor = Pbr.emission_factor.has_value ? Pbr.emission_factor.value_real : 1.0;
        // glTF holds the color within 1 and its strength apart.
        const f64 Brightest = std::max({Color.x, Color.y, Color.z, 1.0});
        Out["emissiveFactor"] = std::array{Color.x / Brightest, Color.y / Brightest, Color.z / Brightest};
        const f64 Strength = Factor * Brightest;
        if (Strength != 1.0) {
            Out["extensions"] =
                core::Json{{"KHR_materials_emissive_strength", {{"emissiveStrength", std::max(Strength, 0.0)}}}};
        }
    }

    [[nodiscard]] core::Json WriteRoughnessMetal(const ufbx_material& Material) {
        const ufbx_material_map& Roughness = Material.pbr.roughness;
        const ufbx_material_map& Metal = Material.pbr.metalness;
        const ufbx_texture* const RoughnessImage = ImageOf(Roughness);
        const ufbx_texture* const MetalImage = ImageOf(Metal);
        const f64 RoughnessValue = Roughness.has_value ? std::clamp<f64>(Roughness.value_real, 0.0, 1.0) : 1.0;
        const f64 MetalValue = Metal.has_value ? std::clamp<f64>(Metal.value_real, 0.0, 1.0) : 0.0;
        core::Json Surface{
            {"roughnessFactor", RoughnessImage != nullptr ? 1.0 : RoughnessValue},
            {"metallicFactor", MetalImage != nullptr ? 1.0 : MetalValue},
        };
        const std::optional<u32> Texture = ShowSameImage(RoughnessImage, MetalImage)
            ? TextureFor(RoughnessImage)
            : MergedRoughnessMetal(RoughnessImage, MetalImage);
        if (Texture.has_value()) {
            Surface["metallicRoughnessTexture"] = core::Json{{"index", *Texture}};
        }
        return Surface;
    }

    [[nodiscard]] std::optional<u32> MergedRoughnessMetal(
        const ufbx_texture* RoughnessImage,
        const ufbx_texture* MetalImage
    ) {
        const std::optional<DecodedImageRgba> Roughness = Decode(RoughnessImage);
        const std::optional<DecodedImageRgba> Metal = Decode(MetalImage);
        if (!Roughness.has_value() && !Metal.has_value()) {
            return std::nullopt;
        }
        return AddTexture(EncodeRoughnessMetalTga(
            Roughness.has_value() ? &*Roughness : nullptr,
            Metal.has_value() ? &*Metal : nullptr
        ));
    }

    [[nodiscard]] std::optional<DecodedImageRgba> Decode(const ufbx_texture* Image) const {
        if (Image == nullptr) {
            return std::nullopt;
        }
        const std::optional<EncodedImage> Encoded = Read(*Image);
        if (!Encoded.has_value()) {
            return std::nullopt;
        }
        core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(*Encoded);
        if (!Decoded || Decoded->IsHdrFloat) {
            PLANA_LOG_WARN("Texture '{}' is left out: it is not an 8-bit image", ToText(Image->filename));
            return std::nullopt;
        }
        return std::move(Decoded).value();
    }

    [[nodiscard]] std::optional<EncodedImage> Read(const ufbx_texture& Image) const {
        const ufbx_texture_file& File = Scene.texture_files[Image.file_index];
        if (File.content.size > 0u) {
            const auto* const Bytes = static_cast<const u8*>(File.content.data);
            return EncodedImage(Bytes, Bytes + File.content.size);
        }
        const std::optional<std::filesystem::path> OnDisk = FindFbxTextureFile(File, FbxFile);
        if (!OnDisk.has_value()) {
            PLANA_LOG_WARN("Texture '{}' of '{}' is not found", ToText(File.filename), PathToUtf8(FbxFile));
            return std::nullopt;
        }
        core::Result<EncodedImage> Bytes = platform::ReadFileBytes(*OnDisk);
        if (!Bytes) {
            PLANA_LOG_WARN("Texture '{}' cannot be read: {}", PathToUtf8(*OnDisk), Bytes.error().Message);
            return std::nullopt;
        }
        return std::move(Bytes).value();
    }

    [[nodiscard]] std::optional<u32> TextureFor(const ufbx_texture* Image) {
        if (Image == nullptr) {
            return std::nullopt;
        }
        if (const auto Found = TextureOfFile.find(Image->file_index); Found != TextureOfFile.end()) {
            return Found->second;
        }
        const std::optional<EncodedImage> Encoded = Read(*Image);
        const std::optional<u32> Texture = Encoded.has_value() ? std::optional(AddTexture(*Encoded)) : std::nullopt;
        TextureOfFile.emplace(Image->file_index, Texture);
        return Texture;
    }

    [[nodiscard]] u32 AddTexture(std::span<const u8> Encoded) {
        const u32 View = Glb.AddBufferView(Encoded);
        const u32 Image = Glb.Append("images", {{"bufferView", View}, {"mimeType", MimeTypeOf(Encoded)}});
        return Glb.Append("textures", {{"source", Image}});
    }

    const ufbx_scene& Scene;
    const std::filesystem::path& FbxFile;
    GlbWriter& Glb;
    std::map<u32, std::optional<u32>> TextureOfFile;
};

}  // namespace

void WriteFbxMaterials(const ufbx_scene& Scene, const std::filesystem::path& FbxFile, GlbWriter& Glb) {
    MaterialWriter Writer(Scene, FbxFile, Glb);
    for (const ufbx_material* const Material : Scene.materials) {
        Writer.Write(*Material);
    }
    if (Scene.materials.count > 0) {
        Glb.Root["extensionsUsed"] = core::Json::MakeArray({"KHR_materials_emissive_strength"});
    }
}

}  // namespace plana::cooker
