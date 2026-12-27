// Draws the scenes that compare_pictures.py describes, as examples/pictures.rs does with the Rust renderer.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobPool.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"

using namespace plana;

namespace {

template <typename Value>
Value Check(core::Result<Value> Result) {
    if (!Result) {
        std::fprintf(stderr, "%s\n", Result.error().Message.c_str());
        std::exit(1);
    }
    if constexpr (!std::is_void_v<Value>) {
        return std::move(*Result);
    }
}

f32 Number(const core::Json& Value, f32 Default) {
    return Value.AsF32().value_or(Default);
}

core::Vec3 Vector(const core::Json& Value, core::Vec3 Default) {
    if (!Value.IsArray()) {
        return Default;
    }
    return {*Value[usize{0}].AsF32(), *Value[1].AsF32(), *Value[2].AsF32()};
}

core::WorldPosition64 Position(const core::Json& Value) {
    return {*Value[usize{0}].AsF64(), *Value[1].AsF64(), *Value[2].AsF64()};
}

core::Vec4 Vector4(const core::Json& Value, core::Vec4 Default) {
    return Value.IsArray() ? core::Vec4{Vector(Value, {}), *Value[3].AsF32()} : Default;
}

core::Quat Rotation(const core::Json& Value) {
    return Value.IsArray() ? glm::angleAxis(*Value[3].AsF32(), glm::normalize(Vector(Value, {})))
                           : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
}

// What the default look leaves off.
void ToonLook(render::RenderToonSettings& Toon) {
    Toon.Shading.Eyes.LayersBlend = 1.0f;
    Toon.Shading.HairShine.StrandSplit = 0.6f;
    Toon.Shading.HairShine.FineStrandStrength = 0.5f;
    Toon.Shading.HairShine.ShadeSphericalBlend = 0.4f;
    Toon.Shading.Shine.FabricRoughnessLookBlend = 0.7f;
    Toon.Shading.Shine.FabricFiberRatio = 0.3f;
    Toon.Shading.Light.ShadeSkyColorBlend = 0.5f;
    Toon.Shading.Light.SkinWarmingRatio = 0.5f;
    for (render::RenderToonRampRow& Row : Toon.RampRows) {
        Row.FirstShadeTint = {0.7f, 0.5f, 0.6f};
        Row.FirstShadeAmountRatio = 0.45f;
        Row.SecondShadeAmountRatio = 0.3f;
    }
}

void TurnOffEffects(render::RenderScene& Scene, const core::Json& Effects) {
    const auto Has = [&Effects](std::string_view Name) {
        for (const core::Json& Effect : Effects.Elements()) {
            if (*Effect.AsString() == Name) {
                return true;
            }
        }
        return false;
    };
    render::RenderPostProcessSettings& Post = Scene.PostProcess;
    Post.AntiAliasing = Has("temporal") ? render::AntiAliasingMode::Taa : render::AntiAliasingMode::None;
    Post.AutoExposureEnabled = false;
    if (!Has("contact_shadows")) {
        Scene.Environment.ContactShadowLengthM = 0.0f;
    }
    if (Has("screen_reflections")) {
        // They come from the averaged picture.
        Post.AntiAliasing = render::AntiAliasingMode::Taa;
    } else {
        Post.ScreenReflections.Quality = render::ScreenReflectionQuality::Off;
    }
    Post.AmbientOcclusion.Enabled = Has("ambient_occlusion");
    Post.Bloom.Enabled = Has("bloom");
    Post.DepthOfField.Enabled = Has("depth_of_field");
    Post.MotionBlur.Enabled = Has("motion_blur");
    Post.RayTracedShadows = Has("ray_traced_shadows");
    Post.Gi.Enabled = Has("gi");
    Post.OcclusionCullingEnabled = Has("occlusion_culling");
    if (!Has("eyes_through_hair")) {
        Scene.Toon.Shading.EyesThroughHair.Enabled = false;
    }
    if (!Has("bangs_shadow")) {
        Scene.Toon.Shading.BangsShadow.Enabled = false;
    }
    if (!Has("outline")) {
        Scene.Toon.Shading.Outline.Enabled = false;
    }
    if (Has("rich_toon_look")) {
        ToonLook(Scene.Toon);
    }
}

render::RenderObject MakeObject(render::RenderScene& Scene, const core::Json& From, u32 BoneCount) {
    render::RenderObject Object;
    Object.EntityId = Scene.Objects.size() + 1;
    const std::string Mesh = *From["mesh"].AsString();
    const auto Builtin = std::ranges::find(asset::BuiltinPrimitiveMeshPaths, Mesh);
    if (Builtin != asset::BuiltinPrimitiveMeshPaths.end()) {
        Object.MeshKind =
            static_cast<render::RenderMeshKind>(Builtin - asset::BuiltinPrimitiveMeshPaths.begin());
    } else {
        Object.CookedMeshPath = core::StringId::FromText(Mesh);
    }
    Object.UseBindlessChecker = From["checker"].AsBool().value_or(false);
    if (const std::string* Material = From["material"].AsString()) {
        Object.MaterialOverridePath = core::StringId::FromText(*Material);
    }
    Object.WaitForAssets = true;
    Object.WorldPosition = Position(From["position"]);
    Object.Rotation = Rotation(From["rotation"]);
    Object.Scale = Vector(From["scale"], core::Vec3{1.0f});
    Object.TintColor = Vector4(From["tint"], core::Vec4{1.0f});
    Object.ShaderParams = Vector4(From["shader_params"], core::Vec4{0.0f});
    Object.ForcedLodLevel = From["lod"].AsI32().value_or(-1);
    Object.CharacterEntityId = From["character"].AsU64();
    if (From["skinned"].AsBool().value_or(false)) {
        Object.HasSkinning = true;
        Object.BoneCount = BoneCount;
        Object.PreviousBonePaletteOffset = 0u;
    }
    if (const std::string* Shading = From["shading"].AsString()) {
        using enum render::RenderShadingModelOverride;
        Object.ShadingOverride = *Shading == "toon" ? Toon : *Shading == "unlit" ? Unlit : LitPbr;
    }
    if (const core::Json& Face = From["face"]; Face.IsObject()) {
        Object.HasFaceFrame = true;
        Object.FaceCenterWorld = Position(Face["center"]);
        Object.FaceForward = Vector(Face["forward"], core::Axis::Forward);
        Object.FaceRight = Vector(Face["right"], core::Axis::Right);
        Object.FaceRadius = Number(Face["radius"], 0.13f);
    }
    const core::Json& Morphs = From["morphs"];
    Object.MorphChannelOffset = static_cast<u32>(Scene.MorphChannels.size());
    Object.MorphChannelCount = static_cast<u32>(Morphs.Size());
    for (const core::Json& Morph : Morphs.Elements()) {
        const f32 Weight = Number(Morph["weight"], 1.0f);
        Scene.MorphChannels.push_back(
            {.TargetIndex = *Morph["index"].AsI32(), .Weight = Weight, .PreviousWeight = Weight}
        );
    }
    return Object;
}

void AddLights(render::RenderScene& Scene, const core::Json& From) {
    for (const core::Json& Light : From["lights"].Elements()) {
        render::RenderLocalLight& Made = Scene.LocalLights.emplace_back();
        const std::string* const Type = Light["type"].AsString();
        if (Type != nullptr && *Type == "spot") {
            Made.Type = render::RenderLocalLightType::Spot;
            Made.InnerConeRadians = Number(Light["inner_cone"], 0.4f);
            Made.OuterConeRadians = Number(Light["outer_cone"], 0.6f);
            Made.ToonKeyLight = Light["toon_key"].AsBool().value_or(false);
        } else if (Type != nullptr && *Type == "rect") {
            Made.Type = render::RenderLocalLightType::Rect;
            const core::Json& Size = Light["half_size"];
            Made.RectHalfSizeM = {*Size[usize{0}].AsF32(), *Size[1].AsF32()};
        }
        Made.WorldPosition = Position(Light["position"]);
        Made.Direction = Vector(Light["direction"], Made.Direction);
        Made.Right = Vector(Light["right"], Made.Right);
        Made.Color = Vector(Light["color"], Made.Color);
        Made.Intensity = Number(Light["intensity"], Made.Intensity);
        Made.RangeM = Number(Light["range"], Made.RangeM);
        Made.CastShadows = Light["shadows"].AsBool().value_or(false);
        Made.EntityId = Scene.LocalLights.size();
    }
    for (const core::Json& Volume : From["gi_volumes"].Elements()) {
        Scene.GiVolumes.push_back({
            .EntityId = Scene.GiVolumes.size() + 1,
            .WorldPosition = Position(Volume["position"]),
            .HalfExtentsM = Vector(Volume["half_extents"], {}),
            .ProbeSpacingM = Number(Volume["spacing"], 1.0f),
        });
    }
    for (const core::Json& Probe : From["reflection_probes"].Elements()) {
        Scene.ReflectionProbes.push_back({
            .EntityId = Scene.ReflectionProbes.size() + 1,
            .WorldPosition = Position(Probe["position"]),
            .HalfExtentsM = Vector(Probe["half_extents"], {}),
            .BlendDistanceM = Number(Probe["blend_distance"], 1.0f),
        });
    }
}

render::RenderScene MakeScene(const core::Json& From, const core::Json& Bones) {
    render::RenderScene Scene;
    const core::Json& Camera = From["camera"];
    Scene.Camera.WorldOrigin = Position(Camera["position"]);
    Scene.Camera.Forward = glm::normalize(Vector(Camera["forward"], core::Axis::Forward));
    Scene.Camera.AspectRatio = Number(From["width"], 0.0f) / Number(From["height"], 0.0f);
    Scene.Environment.SunIntensity = Number(From["sun_intensity"], 3.2f);
    Scene.DirectionToSun = glm::normalize(Vector(From["to_sun"], Scene.DirectionToSun));
    Scene.Environment.SkyIntensity = Number(From["sky_intensity"], Scene.Environment.SkyIntensity);
    if (const std::string* Texture = From["sky_texture"].AsString()) {
        Scene.Environment.SkyTexturePath = *Texture;
        Scene.Environment.SkyYawRadians = Number(From["sky_yaw"], 0.0f);
    }
    TurnOffEffects(Scene, From["effects"]);
    AddLights(Scene, From);

    auto Palette = std::make_shared<render::BonePaletteList>();
    for (const core::Json& Matrix : Bones.Elements()) {
        core::Mat4& Bone = Palette->Matrices.emplace_back();
        for (usize Place = 0; Place < 16; ++Place) {
            Bone[static_cast<i32>(Place / 4)][static_cast<i32>(Place % 4)] = *Matrix[Place].AsF32();
        }
    }
    const u32 BoneCount = static_cast<u32>(Palette->Matrices.size());
    if (BoneCount > 0) {
        static u64 Revision = 0;
        Palette->Slices.push_back({.PoseKey = 1, .Revision = ++Revision, .Offset = 0, .Count = BoneCount});
        Scene.Poses = {.From = Palette, .To = Palette, .Alpha = 1.0f};
        Scene.PreviousPoses = Scene.Poses;
    }
    for (const core::Json& Object : From["objects"].Elements()) {
        Scene.Objects.push_back(MakeObject(Scene, Object, BoneCount));
    }
    return Scene;
}

}  // namespace

// pictures <content folder> <scenes.json> <folder for the pictures>
int main(int Count, char** Arguments) {
    if (Count != 4) {
        return 2;
    }
    std::ostringstream Text;
    Text << std::ifstream(Arguments[2]).rdbuf();
    const core::Json Scenes = Check(core::Json::Parse(Text.str()));

    platform::VirtualFileSystem Files;
    Files.Initialize();
    Files.MountDirectory("engine", Arguments[1], 1000);
    core::JobPool Jobs;
    Jobs.Initialize();
    asset::AssetManager Assets;
    if (!Assets.Initialize(Files, Jobs, "engine://cooked/asset_manifest.json")) {
        std::fprintf(stderr, "no asset manifest\n");
        return 1;
    }
    for (const auto& [Name, From] : Scenes.Members()) {
        render::Renderer Renderer;
        Check(Renderer.Initialize({
            .Width = *From["width"].AsU32(),
            .Height = *From["height"].AsU32(),
            .EnableValidation = false,
            .EnableReadback = true,
            .Files = &Files,
            .Assets = &Assets,
        }));
        const u32 FrameCount = From["frames"].AsU32().value_or(3);
        for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
            const bool Moves = From["first_bones"].IsArray() && Frame + 1 < FrameCount;
            Renderer.SetRenderScene(MakeScene(From, From[Moves ? "first_bones" : "bones"]));
            Check(Renderer.RenderFrame(true));
        }
        render::ImageRgba8 Image;
        const std::string Path = std::string(Arguments[3]) + "/" + Name + ".png";
        if (!Renderer.ReadLastFrameImage(Image) || !render::SavePng(Path, Image, "")) {
            std::fprintf(stderr, "no picture of '%s'\n", Name.c_str());
            return 1;
        }
        std::printf("%s %s\n", Name.c_str(), core::ToCanonicalJsonText(Renderer.Inspect()).c_str());
    }
    return 0;
}
