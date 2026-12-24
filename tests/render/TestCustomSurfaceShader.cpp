#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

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
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/MaterialCooker.h"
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
        Out.Emissive += float3(Input.ShaderParams.x, Input.ShaderParams.y, Input.ShaderParams.z);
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
    const render::ImageRgba8 BrightImage = CaptureWithParams(core::Vec4{6.0f, 6.0f, 6.0f, 0.0f});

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
    const render::ImageRgba8 BaseColorImage = CaptureWithParams(core::Vec4{6.0f, 6.0f, 6.0f, 0.0f});
    CHECK(CenterRegionBrightness(BaseColorImage) < BrightBrightness - 0.25);
    REQUIRE(Engine.TryGetRenderer()->ReloadShaders().Success);
    const render::ImageRgba8 ReloadedImage = CaptureWithParams(core::Vec4{6.0f, 6.0f, 6.0f, 0.0f});
    CHECK(plana::test::MeanAbsoluteDifference(BaseColorImage, ReloadedImage) < 1.0 / 255.0);
    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "Lit"}}));
    const render::ImageRgba8 LitAgainImage = CaptureWithParams(core::Vec4{6.0f, 6.0f, 6.0f, 0.0f});
    CHECK(plana::test::MeanAbsoluteDifference(BrightImage, LitAgainImage) < 1.0 / 255.0);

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

TEST_CASE("A transparent custom surface sees the scene behind it", "[render][shader][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary("scene_behind_shader");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const std::filesystem::path MaterialFile = GameContentRoot / "materials" / "pane.material.json";
    // ShaderParams: x what to show (0 color behind, 1 white where the scene behind is at height y, 2 running stripes),
    // z reactive.
    WriteTextFile(
        GameContentRoot / "shaders" / "Pane.slang",
        R"(import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(0.0, 0.0, 0.0, 1.0);
        Out.Roughness = 1.0;
        Out.Ao = 0.0;
        Out.Reactive = Input.ShaderParams.z;
        Out.Emissive = float3(20.0, 0.0, 0.0);
        if (!Input.Behind.Exists()) {
            return Out;
        }
        if (Input.ShaderParams.x == 0.0) {
            Out.Emissive = Input.Behind.Color(Input.FragmentUv);
        } else if (Input.ShaderParams.x == 1.0) {
            const float3 CameraPosition = Input.WrappedWorldPosition - Input.CameraRelativePosition;
            const float Height = Input.Behind.Position(Input.FragmentUv).y + CameraPosition.y;
            Out.Emissive = abs(Height - Input.ShaderParams.y) < 0.05 ? float3(20.0, 20.0, 20.0) : float3(0.0, 0.0, 0.0);
        } else {
            const float Stripe = step(0.5, frac(Input.WrappedWorldPosition.x * 20.0 + Input.TimeSec * 7.0));
            Out.Emissive = Stripe * float3(4.0, 4.0, 4.0);
        }
        return Out;
    }
};
)"
    );
    WriteTextFile(
        MaterialFile,
        R"({"schema_version": 1, "alpha_mode": "Blend", "custom_shader": "game://shaders/Pane.slang"})"
    );
    REQUIRE(
        cooker::CookMaterialFile(
            platform::PathToUtf8(MaterialFile),
            platform::PathToUtf8(GameContentRoot / "cooked"),
            cooker::MaterialCookOptions{.LogicalKey = "game://materials/pane"}
        )
    );

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-scene-behind", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping scene behind test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));

    world::World& World = Engine.GetWorld();
    const world::EntityId Box = World.FindEntityByName("CenterBox");
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Box.IsValid());
    REQUIRE(Camera.IsValid());
    auto BoxTransform = World.Get<world::TransformComponent>(Box);
    BoxTransform.Position = core::WorldPosition64{0.0, 1.0, 0.0};
    BoxTransform.Scale = core::Vec3{2.0f, 1.0f, 2.0f};
    World.Set(Box, BoxTransform);
    auto CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{0.0, 4.0, 3.0};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-45.0f, 0.0f, 0.0f});
    World.Set(Camera, CameraTransform);
    World.Get<world::MaterialOverrideComponent>(Box).MaterialAssetPath = core::MaterialPath("game://materials/pane");

    const auto CaptureWithParams = [&](const core::Vec4& Params) {
        World.Get<world::MaterialOverrideComponent>(Box).ShaderParams = Params;
        REQUIRE(Engine.StepFrames(12) == 12ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };

    // How strongly the running stripes stand out: they wash out where old frames are blended in.
    const auto StripeContrast = [&](f32 Reactive) {
        const render::ImageRgba8 Image = CaptureWithParams(core::Vec4{2.0f, 0.0f, Reactive, 0.0f});
        const u32 Row = Image.Height / 2u;
        u32 Darkest = 255u;
        u32 Brightest = 0u;
        for (u32 X = Image.Width * 7u / 16u; X < Image.Width * 9u / 16u; ++X) {
            const u32 Green = Image.Pixels[(static_cast<usize>(Row) * Image.Width + X) * 4u + 1u];
            Darkest = std::min(Darkest, Green);
            Brightest = std::max(Brightest, Green);
        }
        return Brightest - Darkest;
    };
    const u32 BlendedContrast = StripeContrast(0.0f);
    const u32 ReactiveContrast = StripeContrast(1.0f);
    CAPTURE(BlendedContrast, ReactiveContrast);
    CHECK(ReactiveContrast > BlendedContrast + 20u);

    plana::test::TurnOffAntiAliasingForGolden(Engine);
    const f64 AtFloorHeight = CenterRegionBrightness(CaptureWithParams(core::Vec4{1.0f, 0.0f, 0.0f, 0.0f}));
    const f64 AboveFloorHeight = CenterRegionBrightness(CaptureWithParams(core::Vec4{1.0f, 1.0f, 0.0f, 0.0f}));
    CAPTURE(AtFloorHeight, AboveFloorHeight);
    CHECK(AtFloorHeight > AboveFloorHeight + 0.5);

    // A pane that shows what is behind it looks as if it were not there.
    const render::ImageRgba8 Through = CaptureWithParams(core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
    World.AddOrReplace<world::VisibilityComponent>(Box, world::VisibilityComponent{.Value = world::Visibility::Hidden});
    const render::ImageRgba8 Without = CaptureWithParams(core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
    const f64 ThroughBrightness = CenterRegionBrightness(Through);
    const f64 WithoutBrightness = CenterRegionBrightness(Without);
    CAPTURE(ThroughBrightness, WithoutBrightness);
    CHECK(std::abs(ThroughBrightness - WithoutBrightness) < 0.02);

    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}
#endif
