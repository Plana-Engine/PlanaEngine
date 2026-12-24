#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/LightUnits.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/MaterialCooker.h"
#include "plana/cooker/TextureCooker.h"
#endif

namespace {

using namespace plana;

void WriteTextFile(const std::filesystem::path& FilePath, std::string_view Text) {
    std::error_code Ec;
    std::filesystem::create_directories(FilePath.parent_path(), Ec);
    std::ofstream Output(FilePath, std::ios::binary | std::ios::trunc);
    REQUIRE(Output.is_open());
    Output << Text;
}

[[nodiscard]] f64 CenterRegionBrightness(const render::ImageRgba8& Image) {
    if (Image.Width == 0u || Image.Height == 0u) {
        return 0.0;
    }
    const u32 StartX = Image.Width * 3u / 8u;
    const u32 EndX = Image.Width * 5u / 8u;
    const u32 StartY = Image.Height * 3u / 8u;
    const u32 EndY = Image.Height * 5u / 8u;
    f64 Sum = 0.0;
    u64 Count = 0;
    for (u32 Y = StartY; Y < EndY; ++Y) {
        for (u32 X = StartX; X < EndX; ++X) {
            const usize Offset = (static_cast<usize>(Y) * Image.Width + X) * 4u;
            Sum += static_cast<f64>(Image.Pixels[Offset]) + static_cast<f64>(Image.Pixels[Offset + 1u]) +
                static_cast<f64>(Image.Pixels[Offset + 2u]);
            ++Count;
        }
    }
    return (Count > 0u) ? (Sum / (static_cast<f64>(Count) * 3.0 * 255.0)) : 0.0;
}

}  // namespace

#if defined(PLANA_HAS_COOKER)
TEST_CASE("Custom Slang ISurfaceMaterial evaluates per-entity ShaderParams", "[render][shader][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary("custom_surface_shader");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const std::filesystem::path CookedDirectory = GameContentRoot / "cooked";
    const std::filesystem::path ShaderFile = GameContentRoot / "shaders" / "PulseSurface.slang";
    const std::filesystem::path MaterialFile = GameContentRoot / "materials" / "pulse.material.json";

    WriteTextFile(
        ShaderFile,
        R"(import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.EmissiveNits += float3(Input.ShaderParams.x, Input.ShaderParams.y, Input.ShaderParams.z);
        return Out;
    }
};
)"
    );
    WriteTextFile(
        MaterialFile,
        R"({
            "schema_version": 1,
            "base_color": [0.05, 0.05, 0.05, 1.0],
            "roughness": 0.8,
            "custom_shader": "game://shaders/PulseSurface.slang"
        })"
    );

    const core::Result<cooker::MaterialCookSummary> Cooked = cooker::CookMaterialFile(
        platform::PathToUtf8(MaterialFile),
        platform::PathToUtf8(CookedDirectory),
        cooker::MaterialCookOptions{.LogicalKey = "game://materials/pulse"}
    );
    REQUIRE(Cooked);

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-custom-surface", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping custom surface shader test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    world::World& World = Engine.GetWorld();
    const world::EntityId Box = World.FindEntityByName("CenterBox");
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Box.IsValid());
    REQUIRE(Camera.IsValid());

    auto BoxTransform = World.Get<world::TransformComponent>(Box);
    BoxTransform.Position = core::WorldPosition64{0.0, 1.0, 0.0};
    BoxTransform.Scale = core::Vec3{2.0f, 2.0f, 2.0f};
    World.Set(Box, BoxTransform);
    auto CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{0.0, 1.0, 4.0};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 0.0f, 0.0f});
    World.Set(Camera, CameraTransform);

    auto& Material = World.Get<world::MaterialOverrideComponent>(Box);
    Material.MaterialAssetPath = core::MaterialPath("game://materials/pulse");

    const auto CaptureWithParams = [&](const core::Vec4& Params) {
        World.Get<world::MaterialOverrideComponent>(Box).ShaderParams = Params;
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };

    const render::ImageRgba8 DarkImage = CaptureWithParams(core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
    const f32 DisplayWhiteNits =
        1.0f / world::light_units::ExposureFromEv100(World.Get<world::ExposureComponent>(Camera).Ev100);
    const core::Vec4 GlowNits{core::Vec3{6.0f * DisplayWhiteNits}, 0.0f};
    const render::ImageRgba8 BrightImage = CaptureWithParams(GlowNits);

    const f64 DarkBrightness = CenterRegionBrightness(DarkImage);
    const f64 BrightBrightness = CenterRegionBrightness(BrightImage);
    const f64 Difference = plana::test::MeanAbsoluteDifference(DarkImage, BrightImage);
    INFO(
        "dark brightness: " << DarkBrightness << ", bright brightness: " << BrightBrightness << ", diff: " << Difference
    );
    CHECK(BrightBrightness > DarkBrightness + 0.25);
    CHECK(Difference > 0.05);

    // The debug views draw it with pipelines of their own, which a shader reload has to make again.
    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "BaseColor"}}));
    const render::ImageRgba8 BaseColorImage = CaptureWithParams(GlowNits);
    CHECK(CenterRegionBrightness(BaseColorImage) < BrightBrightness - 0.25);
    REQUIRE(Engine.TryGetRenderer()->ReloadShaders().Success);
    const render::ImageRgba8 ReloadedImage = CaptureWithParams(GlowNits);
    CHECK(plana::test::MeanAbsoluteDifference(BaseColorImage, ReloadedImage) < 1.0 / 255.0);
    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "Lit"}}));
    const render::ImageRgba8 LitAgainImage = CaptureWithParams(GlowNits);
    CHECK(plana::test::MeanAbsoluteDifference(BrightImage, LitAgainImage) < 1.0 / 255.0);

    World.Get<world::ExposureComponent>(Camera).Ev100 += 12.0f;
    const render::ImageRgba8 GlowAtHighEv = CaptureWithParams(GlowNits);
    const render::ImageRgba8 DarkAtHighEv = CaptureWithParams(core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
    CHECK(CenterRegionBrightness(GlowAtHighEv) < CenterRegionBrightness(DarkAtHighEv) + 0.05);

    const rhi::ValidationStats Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("The material library shaders get wet, dirty and worn", "[render][shader][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::string Shader = GENERATE("LayeredSurface", "CeramicTile");
    CAPTURE(Shader);

    plana::test::ScopedTemporaryDirectory Temporary("material_library_shaders");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const std::filesystem::path MaterialFile = GameContentRoot / "materials" / "surface.material.json";
    // Without textures the pattern noise is an even 1, so the layers cover the whole surface.
    WriteTextFile(
        MaterialFile,
        R"({"schema_version": 1, "base_color": [0.6, 0.6, 0.6, 1.0], "roughness": 0.8,)"
        R"( "custom_shader": "engine://shaders/)" +
            Shader + R"(.slang"})"
    );
    REQUIRE(
        cooker::CookMaterialFile(
            platform::PathToUtf8(MaterialFile),
            platform::PathToUtf8(GameContentRoot / "cooked"),
            cooker::MaterialCookOptions{.LogicalKey = "game://materials/surface"}
        )
    );

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-material-library", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping material library shader test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "BaseColor"}}));
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    world::World& World = Engine.GetWorld();
    const world::EntityId Box = World.FindEntityByName("CenterBox");
    REQUIRE(Box.IsValid());
    World.Get<world::MaterialOverrideComponent>(Box).MaterialAssetPath = core::MaterialPath("game://materials/surface");
    const auto CaptureWithParams = [&](const core::Vec4& Params) {
        World.Get<world::MaterialOverrideComponent>(Box).ShaderParams = Params;
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };

    const render::ImageRgba8 Clean = CaptureWithParams(core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
    const auto DifferenceFromClean = [&](const core::Vec4& Params) {
        return plana::test::MeanAbsoluteDifference(Clean, CaptureWithParams(Params));
    };
    const f64 WetDifference = DifferenceFromClean(core::Vec4{1.0f, 0.0f, 0.0f, 0.0f});
    const f64 DirtDifference = DifferenceFromClean(core::Vec4{0.0f, 1.0f, 0.0f, 0.0f});
    const f64 WearDifference = DifferenceFromClean(core::Vec4{0.0f, 0.0f, 1.0f, 0.0f});
    const f64 CleanAgainDifference = DifferenceFromClean(core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
    CAPTURE(WetDifference, DirtDifference, WearDifference, CleanAgainDifference);
    // Chips and cracks cover little of a tile, so a layer only has to stand out from an unchanged picture.
    CHECK(CleanAgainDifference < 0.00001);
    CHECK(WetDifference > 0.0002);
    CHECK(DirtDifference > 0.0002);
    CHECK(WearDifference > 0.0002);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE(
    "Reflections see the roughness and F0 a custom surface shader sets",
    "[render][shader][cooker][reflections]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary("custom_surface_reflections");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    WriteTextFile(
        GameContentRoot / "shaders" / "WetSurface.slang",
        R"(import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.Roughness = 0.1;
        Out.DielectricF0 = float3(1.0 / 9.0);
        return Out;
    }
};
)"
    );
    const std::string AlphaMode = GENERATE("Opaque", "Blend");
    CAPTURE(AlphaMode);
    const auto CookMaterial = [&](const std::string& Name, f64 Roughness, f64 Ior, bool UsesCustomShader) {
        const std::filesystem::path File = GameContentRoot / "materials" / (Name + ".material.json");
        WriteTextFile(
            File,
            std::format(
                R"({{"schema_version": 1, "base_color": [0.05, 0.05, 0.05, 0.6], "roughness": {}, "ior": {}, "alpha_mode": "{}"{}}})",
                Roughness,
                Ior,
                AlphaMode,
                UsesCustomShader ? R"(, "custom_shader": "game://shaders/WetSurface.slang")" : ""
            )
        );
        REQUIRE(
            cooker::CookMaterialFile(
                platform::PathToUtf8(File),
                platform::PathToUtf8(GameContentRoot / "cooked"),
                cooker::MaterialCookOptions{.LogicalKey = "game://materials/" + Name}
            )
        );
    };
    CookMaterial("dry", 0.9, 1.5, false);
    CookMaterial("smooth", 0.1, 2.0, false);
    CookMaterial("wet", 0.9, 1.5, true);

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-custom-surface-wet", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping custom surface reflection test");
    }
    REQUIRE(Engine.PatchTuning(
        "render",
        core::Json{{"auto_exposure_enabled", false}, {"screen_reflection_quality", "High"}}
    ));

    world::World& World = Engine.GetWorld();
    const world::EntityId Box = World.FindEntityByName("CenterBox");
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Box.IsValid());
    REQUIRE(Camera.IsValid());
    auto BoxTransform = World.Get<world::TransformComponent>(Box);
    BoxTransform.Position = core::WorldPosition64{0.0, 0.1, 1.5};
    BoxTransform.Scale = core::Vec3{6.0f, 0.1f, 4.0f};
    World.Set(Box, BoxTransform);
    auto CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{0.0, 1.2, 5.0};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-12.0f, 0.0f, 0.0f});
    World.Set(Camera, CameraTransform);

    const auto CaptureWithMaterial = [&](const char* Name) {
        World.Get<world::MaterialOverrideComponent>(Box).MaterialAssetPath =
            core::MaterialPath(std::string("game://materials/") + Name);
        REQUIRE(Engine.StepFrames(60) == 60ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };
    const render::ImageRgba8 Dry = CaptureWithMaterial("dry");
    const render::ImageRgba8 Smooth = CaptureWithMaterial("smooth");
    const render::ImageRgba8 Wet = CaptureWithMaterial("wet");

    const f64 SmoothToDry = plana::test::MeanAbsoluteDifference(Smooth, Dry);
    const f64 SmoothToWet = plana::test::MeanAbsoluteDifference(Smooth, Wet);
    INFO("smooth to dry " << SmoothToDry << ", smooth to wet " << SmoothToWet);
    CHECK(SmoothToDry > 0.01);
    CHECK(SmoothToWet < 0.001);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("A sunken relief looks like the same surface that much lower", "[render][shader][cooker][relief]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr f32 DepthM = 0.1f;

    plana::test::ScopedTemporaryDirectory Temporary("relief_surface");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const std::string CookedDirectory = platform::PathToUtf8(GameContentRoot / "cooked");
    const auto CookSurface = [&](const std::string& Name, u8 Height, f32 ReliefDepthM) {
        render::ImageRgba8 Stripes{.Width = 256u, .Height = 256u, .Pixels = std::vector<u8>(256u * 256u * 4u)};
        for (u32 Texel = 0; Texel < 256u * 256u; ++Texel) {
            const bool IsWhite = ((Texel % 256u) / 16u + (Texel / 256u) / 16u) % 2u == 0u;
            for (u32 Channel = 0; Channel < 3u; ++Channel) {
                Stripes.Pixels[Texel * 4u + Channel] = IsWhite ? 230u : 25u;
            }
            Stripes.Pixels[Texel * 4u + 3u] = Height;
        }
        const std::filesystem::path TextureFile = GameContentRoot / "textures" / (Name + ".png");
        const std::filesystem::path MaterialFile = GameContentRoot / "materials" / (Name + ".material.json");
        WriteTextFile(
            MaterialFile,
            std::format(
                R"({{"schema_version": 1, "albedo_texture": "game://textures/{}", "relief_depth_m": {}}})",
                Name,
                ReliefDepthM
            )
        );
        std::filesystem::create_directories(TextureFile.parent_path());
        REQUIRE(render::SavePng(TextureFile, Stripes));
        REQUIRE(
            cooker::CookImageFile(
                platform::PathToUtf8(TextureFile),
                CookedDirectory,
                "game://textures/" + Name,
                true,
                true
            )
        );
        REQUIRE(
            cooker::CookMaterialFile(
                platform::PathToUtf8(MaterialFile),
                CookedDirectory,
                cooker::MaterialCookOptions{.LogicalKey = "game://materials/" + Name}
            )
        );
    };
    CookSurface("flat", 0u, 0.0f);
    CookSurface("low", 0u, DepthM);
    CookSurface("high", 255u, DepthM);

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-relief-surface", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping relief surface test");
    }
    REQUIRE(
        Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}, {"visualization_mode", "BaseColor"}})
    );
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    // The camera looks down at 45 degrees and sees nothing but the top of the box.
    world::World& World = Engine.GetWorld();
    const world::EntityId Box = World.FindEntityByName("CenterBox");
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Box.IsValid());
    REQUIRE(Camera.IsValid());
    auto CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{0.0, 3.0, 2.0};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-45.0f, 0.0f, 0.0f});
    World.Set(Camera, CameraTransform);
    World.Get<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{20.0f};

    const auto Capture = [&](const std::string& Name, f32 TopM) {
        auto BoxTransform = World.Get<world::TransformComponent>(Box);
        BoxTransform.Position = core::WorldPosition64{0.0, static_cast<f64>(TopM) - 1.0, 0.0};
        BoxTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{});
        BoxTransform.Scale = core::Vec3{2.0f, 2.0f, 2.0f};
        World.Set(Box, BoxTransform);
        World.Get<world::MaterialOverrideComponent>(Box).MaterialAssetPath =
            core::MaterialPath("game://materials/" + Name);
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        plana::test::SaveTestImage("relief_" + Name + (TopM < 1.0f ? "_lower" : ""), Image);
        return Image;
    };
    const render::ImageRgba8 Flat = Capture("flat", 1.0f);
    const render::ImageRgba8 FlatLower = Capture("flat", 1.0f - DepthM);
    const render::ImageRgba8 Low = Capture("low", 1.0f);
    const render::ImageRgba8 High = Capture("high", 1.0f);

    const f64 FlatToFlatLower = plana::test::MeanAbsoluteDifference(Flat, FlatLower);
    const f64 LowToFlatLower = plana::test::MeanAbsoluteDifference(Low, FlatLower);
    const f64 HighToFlat = plana::test::MeanAbsoluteDifference(High, Flat);
    CAPTURE(FlatToFlatLower, LowToFlatLower, HighToFlat);
    CHECK(FlatToFlatLower > 0.1);
    CHECK(LowToFlatLower < 0.01);
    CHECK(HighToFlat < 0.0001);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("A hole a custom surface shader cuts shows what is behind it", "[render][shader][cooker][occlusion]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary("custom_surface_hole");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    WriteTextFile(
        GameContentRoot / "shaders" / "HoleSurface.slang",
        R"(import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor.a = Input.ShaderParams.x;
        return Out;
    }
};
)"
    );
    const std::filesystem::path MaterialFile = GameContentRoot / "materials" / "hole.material.json";
    WriteTextFile(
        MaterialFile,
        R"({"schema_version": 1, "alpha_mode": "Mask", "custom_shader": "game://shaders/HoleSurface.slang"})"
    );
    REQUIRE(
        cooker::CookMaterialFile(
            platform::PathToUtf8(MaterialFile),
            platform::PathToUtf8(GameContentRoot / "cooked"),
            cooker::MaterialCookOptions{.LogicalKey = "game://materials/hole"}
        )
    );

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-custom-surface-hole", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping custom surface hole test");
    }
    const bool OcclusionCulling = GENERATE(true, false);
    CAPTURE(OcclusionCulling);
    REQUIRE(Engine.PatchTuning(
        "render",
        core::Json{{"auto_exposure_enabled", false}, {"occlusion_culling_enabled", OcclusionCulling}}
    ));
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    world::World& World = Engine.GetWorld();
    const world::EntityId Box = World.FindEntityByName("CenterBox");
    REQUIRE(Box.IsValid());
    World.Get<world::MeshComponent>(Box).CastShadows = false;
    World.Get<world::MaterialOverrideComponent>(Box).MaterialAssetPath = core::MaterialPath("game://materials/hole");
    const auto CaptureBox = [&](f32 Alpha, f64 HeightM) {
        World.Get<world::MaterialOverrideComponent>(Box).ShaderParams = core::Vec4{Alpha, 0.0f, 0.0f, 0.0f};
        auto Transform = World.Get<world::TransformComponent>(Box);
        Transform.Position = core::WorldPosition64{0.0, HeightM, 0.0};
        World.Set(Box, Transform);
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };
    const render::ImageRgba8 Solid = CaptureBox(1.0f, 1.0);
    const render::ImageRgba8 Hole = CaptureBox(0.0f, 1.0);
    const render::ImageRgba8 WithoutBox = CaptureBox(1.0f, -1000.0);
    CHECK(plana::test::MeanAbsoluteDifference(Solid, WithoutBox) > 0.005);
    CHECK(plana::test::MeanAbsoluteDifference(Hole, WithoutBox) < 0.0005);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("Custom surfaces are culled and drawn like all others", "[render][shader][cooker][occlusion]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary("custom_surface_culling");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const std::string CookedDirectory = platform::PathToUtf8(GameContentRoot / "cooked");
    WriteTextFile(
        GameContentRoot / "shaders" / "SameSurface.slang",
        R"(import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        return DefaultSurfaceMaterial().EvaluateSurface(Input);
    }
};
)"
    );
    const auto CookSurface = [&](const std::string& Name, const std::string& Fields) {
        const std::filesystem::path MaterialFile = GameContentRoot / "materials" / (Name + ".material.json");
        WriteTextFile(MaterialFile, R"({"schema_version": 1, "base_color": [0.8, 0.3, 0.2, 1.0])" + Fields + "}");
        REQUIRE(
            cooker::CookMaterialFile(
                platform::PathToUtf8(MaterialFile),
                CookedDirectory,
                cooker::MaterialCookOptions{.LogicalKey = "game://materials/" + Name}
            )
        );
    };
    CookSurface("engine", "");
    CookSurface("custom", R"(, "custom_shader": "game://shaders/SameSurface.slang")");

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-custom-surface-culling", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping custom surface culling test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    struct Result {
        render::ImageRgba8 Image;
        render::RenderFrameStats Stats;
    };
    world::World& World = Engine.GetWorld();
    const world::EntityId Box = World.FindEntityByName("CenterBox");
    REQUIRE(Box.IsValid());
    const auto Draw = [&](const std::string& Material, f64 HeightM) {
        World.Get<world::MaterialOverrideComponent>(Box).MaterialAssetPath =
            core::MaterialPath("game://materials/" + Material);
        auto Transform = World.Get<world::TransformComponent>(Box);
        Transform.Position = core::WorldPosition64{0.0, HeightM, 0.0};
        World.Set(Box, Transform);
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        Result Drawn{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Drawn.Image, true));
        Drawn.Stats = Engine.TryGetRenderer()->GetLastFrameStats();
        return Drawn;
    };
    const Result EngineSeen = Draw("engine", 1.0);
    const Result CustomSeen = Draw("custom", 1.0);
    const Result EngineBelowGround = Draw("engine", -2.0);
    const Result CustomBelowGround = Draw("custom", -2.0);

    CHECK(EngineBelowGround.Stats.OcclusionCulledInstances > EngineSeen.Stats.OcclusionCulledInstances);
    CHECK(CustomSeen.Stats.OcclusionCulledInstances == EngineSeen.Stats.OcclusionCulledInstances);
    CHECK(CustomBelowGround.Stats.OcclusionCulledInstances == EngineBelowGround.Stats.OcclusionCulledInstances);
    CHECK(plana::test::MeanAbsoluteDifference(EngineSeen.Image, EngineBelowGround.Image) > 0.005);
    CHECK(plana::test::MeanAbsoluteDifference(CustomSeen.Image, EngineSeen.Image) < 0.0005);
    CHECK(plana::test::MeanAbsoluteDifference(CustomBelowGround.Image, EngineBelowGround.Image) < 0.0005);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}
#endif
