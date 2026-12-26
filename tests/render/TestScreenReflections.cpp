#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/LightUnits.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/MaterialCooker.h"
#endif

using namespace plana;

namespace {

[[nodiscard]] render::RenderScene MakeFloorScene(
    render::AntiAliasingMode AntiAliasing,
    render::ScreenReflectionQuality Quality,
    render::VisualizationMode Mode
) {
    render::RenderScene Scene{};
    Scene.Environment.SunIntensity = 3.2f;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.2, 3.5};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.45f, -1.0f});
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = AntiAliasing;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.VisualizationMode = Mode;
    Scene.PostProcess.ScreenReflections.Quality = Quality;
    Scene.PostProcess.ScreenReflections.MaxRoughness = 1.0f;

    render::RenderObject Floor{};
    Floor.MeshKind = render::RenderMeshKind::Box;
    Floor.UseBindlessChecker = false;
    Floor.WorldPosition = core::WorldPosition64{0.0, -0.05, 0.0};
    Floor.Scale = core::Vec3{12.0f, 0.1f, 12.0f};
    Floor.TintColor = core::Vec4{0.4f, 0.4f, 0.4f, 1.0f};
    Scene.Objects.push_back(Floor);

    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WorldPosition = core::WorldPosition64{0.0, 0.5, -0.5};
    Box.TintColor = core::Vec4{1.0f, 0.05f, 0.05f, 1.0f};
    Scene.Objects.push_back(Box);
    return Scene;
}

render::ImageRgba8 RenderFloor(render::Renderer& TargetRenderer, const render::RenderScene& Scene, u32 FrameCount) {
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    return Image;
}

[[nodiscard]] double LitShare(const render::ImageRgba8& Image) {
    usize Hits = 0;
    const usize Count = usize{Image.Width} * Image.Height;
    for (usize Index = 0; Index < Count; ++Index) {
        const u8 Brightest =
            std::max({Image.Pixels[Index * 4u], Image.Pixels[Index * 4u + 1u], Image.Pixels[Index * 4u + 2u]});
        if (Brightest > 8u) {
            ++Hits;
        }
    }
    return static_cast<double>(Hits) / static_cast<double>(Count);
}

}  // namespace

TEST_CASE("Screen-space reflections run only with TAA history and reflect the scene", "[render][reflections]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping screen-space reflection test");
    }
    const render::VisualizationMode Lit = render::VisualizationMode::Lit;
    const render::VisualizationMode ReflectionsView = render::VisualizationMode::ScreenReflections;

    const render::ImageRgba8 Off = RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Taa, render::ScreenReflectionQuality::Off, Lit),
        3u
    );
    CHECK_FALSE(plana::test::GraphHasPass(TargetRenderer, "ScreenReflectionTracePass"));
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().ScreenReflectionsRendered);

    RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Fxaa, render::ScreenReflectionQuality::Medium, Lit),
        3u
    );
    CHECK_FALSE(plana::test::GraphHasPass(TargetRenderer, "ScreenReflectionTracePass"));
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().ScreenReflectionsRendered);

    RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Taa, render::ScreenReflectionQuality::Medium, Lit),
        1u
    );
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().ScreenReflectionsRendered);
    const render::ImageRgba8 On = RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Taa, render::ScreenReflectionQuality::Medium, Lit),
        4u
    );
    CHECK(plana::test::GraphHasPass(TargetRenderer, "ScreenReflectionTracePass"));
    CHECK(plana::test::GraphHasPass(TargetRenderer, "ScreenReflectionResolvePass"));
    CHECK(TargetRenderer.GetLastFrameStats().ScreenReflectionsRendered);
    CHECK(TargetRenderer.GetLastFrameStats().DepthPrepassRendered);
    test::SaveTestImage("screen_reflections_off", Off);
    test::SaveTestImage("screen_reflections_on", On);
    const render::ImageDiffResult Diff = render::CompareGoldenImage(On, Off);
    INFO("Reflections RMSE=" << Diff.Rmse << " MaxDelta=" << static_cast<i32>(Diff.MaxChannelDelta));
    CHECK(Diff.MaxChannelDelta > 8u);

    const render::ImageRgba8 Hits = RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Taa, render::ScreenReflectionQuality::Medium, ReflectionsView),
        4u
    );
    test::SaveTestImage("screen_reflections_hits", Hits);
    const double HitShare = LitShare(Hits);
    INFO("reflection hit share " << HitShare);
    CHECK(HitShare > 0.01);
    CHECK(HitShare < 0.9);

    RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Taa, render::ScreenReflectionQuality::High, Lit),
        3u
    );
    CHECK(TargetRenderer.GetLastFrameStats().ScreenReflectionsRendered);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
}

#if defined(PLANA_HAS_COOKER)
namespace {

struct MirrorFloorOptions {
    f32 FloorRoughness = 0.0f;
    // Below 1 the floor is a pane of glass over the black sky.
    f32 FloorOpacity = 1.0f;
    f32 CameraPitchDegrees = 0.0f;
    f32 WallHeightM = 8.0f;
    f32 WallWidthM = 40.0f;
    f32 WallGlow = 0.5f;
    std::string_view Quality = "Medium";
    // The floor left of this X has another roughness: black and too rough to trace at 1, a dull metal below.
    f32 RoughLeftOfM = -20.0f;
    f32 LeftRoughness = 1.0f;
    // How far the camera walks to the right in each of the frames before the picture.
    f32 CameraStepM = 0.0f;
    // Bars of the material of the floor, this wide and four times as far apart, over the floor that is too rough.
    f32 BarWidthM = 0.0f;
    // A pane of glass this bright right in front of the wall.
    f32 PaneGlow = 0.0f;
};

struct MirrorFloorResult {
    render::ImageRgba8 Image;
    // The same view after the camera has stood still.
    render::ImageRgba8 HeldImage;
    bool ScreenReflectionsRendered = false;
    bool SupportsRayQuery = false;
    u64 ValidationErrorCount = 0;
};

// A thin glowing wall far behind a shiny floor under a black sky; none means the GPU is unavailable.
[[nodiscard]] std::optional<MirrorFloorResult> RenderMirrorFloor(const MirrorFloorOptions& Options) {
    const plana::test::ScopedTemporaryDirectory Temporary("screen_reflection_mirror");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const auto WriteText = [&](std::string_view RelativePath, std::string_view Text) {
        const std::filesystem::path FilePath = GameContentRoot / RelativePath;
        std::error_code Ec;
        std::filesystem::create_directories(FilePath.parent_path(), Ec);
        std::ofstream Output(FilePath, std::ios::binary | std::ios::trunc);
        REQUIRE(Output.is_open());
        Output << Text;
    };
    WriteText(
        "materials/mirror.material.json",
        std::format(
            R"({{"schema_version": 1, "base_color": [1.0, 1.0, 1.0, {}], "metallic": 1.0, "roughness": {}, "alpha_mode": "{}"}})",
            Options.FloorOpacity,
            Options.FloorRoughness,
            Options.FloorOpacity < 1.0f ? "Blend" : "Opaque"
        )
    );
    WriteText(
        "materials/rough.material.json",
        std::format(
            R"({{"schema_version": 1, "base_color": [{0}, {0}, {0}, 1.0], "metallic": {0}, "roughness": {1}}})",
            Options.LeftRoughness < 1.0f ? 1.0f : 0.0f,
            Options.LeftRoughness
        )
    );
    WriteText(
        "materials/glow.material.json",
        std::format(
            R"({{"schema_version": 1, "base_color": [0.0, 0.0, 0.0, 1.0], "roughness": 1.0, "emissive_nits": [{}, 0.0, 0.0]}})",
            Options.WallGlow / world::light_units::ExposureFromEv100(world::ExposureComponent{}.Ev100)
        )
    );
    std::string ExtraEntities;
    for (i32 Bar = -40; Options.BarWidthM > 0.0f && Bar <= 40; ++Bar) {
        ExtraEntities += std::format(
            R"({{"name": "Bar{}", "components": {{
                "Mesh": {{"mesh_asset_path": "engine://primitives/box"}},
                "MaterialOverride": {{"material_asset_path": "game://materials/mirror"}},
                "Transform": {{"position": [{}, 0.3, 0.0], "scale": [{}, 0.01, 8.0]}}
            }}}},)",
            Bar,
            static_cast<f32>(Bar) * Options.BarWidthM * 4.0f,
            Options.BarWidthM
        );
    }
    WriteText(
        "materials/pane.material.json",
        std::format(
            R"({{"schema_version": 1, "base_color": [0.0, 0.0, 0.0, 0.5], "roughness": 0.2, "emissive_nits": [{}, 0.0, 0.0], "alpha_mode": "Blend"}})",
            Options.PaneGlow / world::light_units::ExposureFromEv100(world::ExposureComponent{}.Ev100)
        )
    );
    if (Options.PaneGlow > 0.0f) {
        ExtraEntities += std::format(
            R"({{"name": "Pane", "components": {{
                "Mesh": {{"mesh_asset_path": "engine://primitives/box"}},
                "MaterialOverride": {{"material_asset_path": "game://materials/pane"}},
                "Transform": {{"position": [0.0, {}, -9.95], "scale": [{}, {}, 0.02]}}
            }}}},)",
            Options.WallHeightM * 0.5f,
            Options.WallWidthM,
            Options.WallHeightM
        );
    }
    WriteText(
        "scenes/mirror.scene.json",
        std::format(
            R"({{
        "schema_version": 5,
        "scene_name": "mirror",
        "entities": [{}
            {{"name": "Sky", "components": {{"Environment": {{"sky_luminance_nits": 0.0}}}}}},
            {{"name": "Camera", "components": {{
                "Camera": {{}}, "Exposure": {{}}, "Projection": {{}},
                "Transform": {{"position": [0.0, 1.5, 4.0], "rotation": [{}, 0.0, 0.0]}}
            }}}},
            {{"name": "Floor", "components": {{
                "Mesh": {{"mesh_asset_path": "engine://primitives/box"}},
                "MaterialOverride": {{"material_asset_path": "game://materials/mirror"}},
                "Transform": {{"position": [{}, -0.05, 0.0], "scale": [40.0, 0.1, 40.0]}}
            }}}},
            {{"name": "RoughFloor", "components": {{
                "Mesh": {{"mesh_asset_path": "engine://primitives/box"}},
                "MaterialOverride": {{"material_asset_path": "game://materials/rough"}},
                "Transform": {{"position": [{}, -0.05, 0.0], "scale": [40.0, 0.1, 40.0]}}
            }}}},
            {{"name": "Wall", "components": {{
                "Mesh": {{"mesh_asset_path": "engine://primitives/box"}},
                "MaterialOverride": {{"material_asset_path": "game://materials/glow"}},
                "Transform": {{"position": [0.0, {}, -10.0], "scale": [{}, {}, 0.02]}}
            }}}}
        ]
    }})",
            ExtraEntities,
            Options.CameraPitchDegrees,
            Options.RoughLeftOfM + 20.0f,
            Options.RoughLeftOfM - 20.0f,
            Options.WallHeightM * 0.5f,
            Options.WallWidthM,
            Options.WallHeightM
        )
    );
    for (const std::string_view Name : {"mirror", "rough", "glow", "pane"}) {
        REQUIRE(
            cooker::CookMaterialFile(
                platform::PathToUtf8(GameContentRoot / "materials" / (std::string(Name) + ".material.json")),
                platform::PathToUtf8(GameContentRoot / "cooked"),
                cooker::MaterialCookOptions{.LogicalKey = "game://materials/" + std::string(Name)}
            )
        );
    }

    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-screen-reflection-mirror", "game://scenes/mirror.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        return std::nullopt;
    }
    REQUIRE(Engine.PatchTuning(
        "render",
        core::Json{{"auto_exposure_enabled", false}, {"screen_reflection_quality", Options.Quality}}
    ));
    constexpr u32 FrameCount = 20u;
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.FindEntityByName("Camera");
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        const u32 FramesLeft = FrameCount - 1u - Frame;
        auto View = World.Get<world::TransformComponent>(Camera);
        View.Position.X = -static_cast<f64>(Options.CameraStepM) * static_cast<f64>(FramesLeft);
        World.Set(Camera, View);
        REQUIRE(Engine.StepFrames(1) == 1ULL);
    }
    MirrorFloorResult Result{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Result.Image, true));
    REQUIRE(Engine.StepFrames(FrameCount) == FrameCount);
    REQUIRE(Engine.RenderAndCaptureOffscreen(Result.HeldImage, true));
    Result.ScreenReflectionsRendered = Engine.TryGetRenderer()->GetLastFrameStats().ScreenReflectionsRendered;
    Result.SupportsRayQuery = Engine.TryGetRenderer()->GetDevice().GetProperties().SupportsRayQuery;
    Result.ValidationErrorCount = Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount;
    Engine.Shutdown();
    return Result;
}

[[nodiscard]] i32 RedAt(const render::ImageRgba8& Image, u32 X, u32 Y) {
    return static_cast<i32>(Image.Pixels[(static_cast<usize>(Y) * Image.Width + X) * 4u]);
}

struct RedRange {
    i32 Darkest = 255;
    i32 Brightest = 0;
};

// The middle of the picture, away from the fade at the screen border.
[[nodiscard]] RedRange FloorRed(const render::ImageRgba8& Image) {
    RedRange Range{};
    for (u32 Y = Image.Height * 5u / 8u; Y < Image.Height * 7u / 8u; ++Y) {
        for (u32 X = Image.Width / 4u; X < Image.Width * 3u / 4u; ++X) {
            Range.Darkest = std::min(Range.Darkest, RedAt(Image, X, Y));
            Range.Brightest = std::max(Range.Brightest, RedAt(Image, X, Y));
        }
    }
    return Range;
}

[[nodiscard]] double MeanFloorRed(const render::ImageRgba8& Image) {
    double Sum = 0.0;
    u32 Count = 0;
    for (u32 Y = Image.Height * 5u / 8u; Y < Image.Height * 7u / 8u; ++Y) {
        for (u32 X = Image.Width / 4u; X < Image.Width * 3u / 4u; ++X) {
            Sum += RedAt(Image, X, Y);
            ++Count;
        }
    }
    return Sum / Count;
}

// The lit floor pixel of the first picture that lost most light in the second, two pixels away from any dark one.
[[nodiscard]] double DarkestShareOf(const render::ImageRgba8& Held, const render::ImageRgba8& Walking) {
    constexpr i32 LitRed = 100;
    double Darkest = 1.0;
    for (u32 Y = Held.Height * 5u / 8u; Y < Held.Height * 7u / 8u; ++Y) {
        for (u32 X = Held.Width / 4u; X < Held.Width * 3u / 4u; ++X) {
            if (RedAt(Held, X - 2u, Y) > LitRed && RedAt(Held, X, Y) > LitRed) {
                Darkest = std::min(Darkest, static_cast<double>(RedAt(Walking, X, Y)) / RedAt(Held, X, Y));
            }
        }
    }
    return Darkest;
}

// How much red the first dark pixels right of a bright area gain in the second picture, on average.
[[nodiscard]] double LightGainedInTheDark(const render::ImageRgba8& Held, const render::ImageRgba8& Walking) {
    constexpr i32 DarkRed = 12;
    double Gained = 0.0;
    u32 Count = 0;
    for (u32 Y = Held.Height * 5u / 8u; Y < Held.Height * 7u / 8u; ++Y) {
        for (u32 X = 4u; X < Held.Width - 4u; ++X) {
            if (RedAt(Held, X, Y) < DarkRed && RedAt(Held, X - 4u, Y) >= DarkRed) {
                Gained += RedAt(Walking, X, Y) - RedAt(Held, X, Y);
                ++Count;
            }
        }
    }
    REQUIRE(Count > 0u);
    return Gained / Count;
}

// How much a floor pixel differs from the mean of its neighbours, as a share of the light on the floor.
[[nodiscard]] double FloorGrain(const render::ImageRgba8& Image) {
    constexpr u32 Reach = 3u;
    double Difference = 0.0;
    double Light = 0.0;
    for (u32 Y = Image.Height * 5u / 8u; Y < Image.Height * 7u / 8u; ++Y) {
        for (u32 X = Image.Width / 4u; X < Image.Width * 3u / 4u; ++X) {
            double Neighbours = 0.0;
            for (u32 TapY = Y - Reach; TapY <= Y + Reach; ++TapY) {
                for (u32 TapX = X - Reach; TapX <= X + Reach; ++TapX) {
                    Neighbours += RedAt(Image, TapX, TapY);
                }
            }
            Difference += std::abs(RedAt(Image, X, Y) - Neighbours / ((2.0 * Reach + 1.0) * (2.0 * Reach + 1.0)));
            Light += RedAt(Image, X, Y);
        }
    }
    return Difference / Light;
}

// How much the light changes from pixel to pixel along bars that run up the picture, as a share of that light.
[[nodiscard]] double GrainAlongBars(const render::ImageRgba8& Image) {
    double Difference = 0.0;
    double Light = 0.0;
    for (u32 Y = Image.Height * 5u / 8u; Y < Image.Height * 7u / 8u; ++Y) {
        for (u32 X = Image.Width / 4u; X < Image.Width * 3u / 4u; ++X) {
            Difference += std::abs(2 * RedAt(Image, X, Y) - RedAt(Image, X, Y - 1u) - RedAt(Image, X, Y + 1u)) * 0.5;
            Light += RedAt(Image, X, Y);
        }
    }
    return Difference / Light;
}

}  // namespace

TEST_CASE("Every pixel of a mirror floor reflects the far wall it faces", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // One step of the march is much longer than the wall is thick.
    const std::optional<MirrorFloorResult> Result = RenderMirrorFloor({});
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping mirror floor test");
    }
    test::SaveTestImage("screen_reflections_mirror_floor", Result->Image);
    CHECK(Result->ScreenReflectionsRendered);

    const i32 Wall = RedAt(Result->Image, Result->Image.Width / 2u, Result->Image.Height / 4u);
    const i32 Darkest = FloorRed(Result->Image).Darkest;
    INFO("red of the wall " << Wall << ", of the darkest floor pixel " << Darkest);
    CHECK(Wall > 100);
    CHECK(Darkest > Wall * 9 / 10);
    CHECK(Result->ValidationErrorCount == 0u);
}

TEST_CASE("A rough floor spreads a small bright light smoothly", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // Only a few rays of each pixel find so small a light, and each of them is very bright.
    const std::optional<MirrorFloorResult> Result =
        RenderMirrorFloor({.FloorRoughness = 0.4f, .WallHeightM = 3.0f, .WallWidthM = 0.3f, .WallGlow = 20.0f});
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping rough floor test");
    }
    test::SaveTestImage("screen_reflections_small_bright_light", Result->Image);
    CHECK(Result->ScreenReflectionsRendered);
    CHECK(Result->ValidationErrorCount == 0u);

    const double Grain = FloorGrain(Result->Image);
    INFO("grain " << Grain << ", brightest floor red " << FloorRed(Result->Image).Brightest);
    CHECK(FloorRed(Result->Image).Brightest > 20);
    CHECK(Grain < 0.05);
}

TEST_CASE(
    "A reflection next to a rough floor keeps its light while the camera walks",
    "[render][reflections][cooker]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    constexpr f32 RoughLeftOfM = -0.3f;
    const std::optional<MirrorFloorResult> Result = RenderMirrorFloor(
        {.FloorRoughness = 0.2f, .Quality = "High", .RoughLeftOfM = RoughLeftOfM, .CameraStepM = 0.05f}
    );
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping walking reflection test");
    }
    test::SaveTestImage("screen_reflections_walking", Result->Image);
    test::SaveTestImage("screen_reflections_walking_held", Result->HeldImage);
    CHECK(Result->ScreenReflectionsRendered);
    CHECK(Result->ValidationErrorCount == 0u);

    const double KeptLight = DarkestShareOf(Result->HeldImage, Result->Image);
    INFO("the darkest place keeps " << KeptLight << " of its light");
    CHECK(FloorRed(Result->HeldImage).Brightest > 100);
    CHECK(KeptLight > 0.85);
}

TEST_CASE("A dark puddle beside a bright rough road has no line at its shore", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // The water at the shore mirrors the black sky beside the wall, and the road blurs the light of the wall.
    const std::optional<MirrorFloorResult> Result = RenderMirrorFloor({
        .FloorRoughness = 0.045f,
        .WallWidthM = 2.0f,
        .WallGlow = 20.0f,
        .Quality = "High",
        .RoughLeftOfM = -1.2f,
        .LeftRoughness = 0.5f,
        .CameraStepM = 0.02f,
    });
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping puddle shore test");
    }
    test::SaveTestImage("screen_reflections_shore", Result->Image);
    test::SaveTestImage("screen_reflections_shore_held", Result->HeldImage);
    CHECK(Result->ValidationErrorCount == 0u);

    const double Gained = LightGainedInTheDark(Result->HeldImage, Result->Image);
    INFO("the shore gains " << Gained << " while the camera walks");
    CHECK(Gained < 3.0);
}

TEST_CASE("Glass reflects as much light as an opaque surface", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::optional<MirrorFloorResult> Opaque = RenderMirrorFloor({.FloorRoughness = 0.2f, .Quality = "High"});
    if (!Opaque) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping glass reflection test");
    }
    const MirrorFloorResult Glass =
        test::ValueOf(RenderMirrorFloor({.FloorRoughness = 0.2f, .FloorOpacity = 0.35f, .Quality = "High"}));
    test::SaveTestImage("screen_reflections_glass", Glass.Image);
    CHECK(Glass.ScreenReflectionsRendered);
    CHECK(Glass.ValidationErrorCount == 0u);

    const RedRange OpaqueRed = FloorRed(Opaque->Image);
    const RedRange GlassRed = FloorRed(Glass.Image);
    INFO("opaque " << OpaqueRed.Darkest << " to " << OpaqueRed.Brightest);
    INFO("glass " << GlassRed.Darkest << " to " << GlassRed.Brightest);
    CHECK(OpaqueRed.Darkest > 100);
    CHECK(GlassRed.Darkest > OpaqueRed.Darkest * 9 / 10);
    CHECK(GlassRed.Brightest < OpaqueRed.Brightest * 11 / 10);
}

TEST_CASE("A floor reflects a wall outside the picture when the GPU traces rays", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const f32 Roughness = GENERATE(0.0f, 0.2f);
    const std::optional<MirrorFloorResult> Result = RenderMirrorFloor(
        {.FloorRoughness = Roughness, .CameraPitchDegrees = -45.0f, .WallHeightM = 80.0f, .Quality = "High"}
    );
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping off-screen reflection test");
    }
    if (!Result->SupportsRayQuery) {
        SKIP("The device has no ray queries, so reflections show only what is on the screen");
    }
    test::SaveTestImage(std::format("screen_reflections_off_screen_wall_{:.1f}", Roughness), Result->Image);
    CHECK(Result->ScreenReflectionsRendered);
    CHECK(Result->ValidationErrorCount == 0u);

    const RedRange Floor = FloorRed(Result->Image);
    INFO("roughness " << Roughness << ", floor red " << Floor.Darkest << " to " << Floor.Brightest);
    CHECK(Floor.Darkest > 100);
    CHECK(Floor.Darkest > Floor.Brightest * 9 / 10);
}
TEST_CASE("A rough floor reflects a wall outside the picture without grain", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // The roughness is above the limit of the settings, where one pixel in four traces a ray.
    const std::optional<MirrorFloorResult> Result = RenderMirrorFloor(
        {.FloorRoughness = 0.7f, .CameraPitchDegrees = -45.0f, .WallHeightM = 80.0f, .Quality = "High"}
    );
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping rough reflection test");
    }
    if (!Result->SupportsRayQuery) {
        SKIP("The device has no ray queries, so rough surfaces show only the reflection probes");
    }
    test::SaveTestImage("screen_reflections_rough_floor", Result->Image);
    CHECK(Result->ScreenReflectionsRendered);
    CHECK(Result->ValidationErrorCount == 0u);

    const double Grain = FloorGrain(Result->Image);
    INFO("grain " << Grain << ", darkest floor red " << FloorRed(Result->Image).Darkest);
    CHECK(FloorRed(Result->Image).Darkest > 60);
    CHECK(Grain < 0.05);
}

TEST_CASE("A wall behind a glowing pane does not reflect the light of the pane", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // Rays pass through glass and hit the black wall, while the picture shows the pane at the same place.
    const std::optional<MirrorFloorResult> Result =
        RenderMirrorFloor({.FloorRoughness = 0.2f, .WallGlow = 0.0f, .Quality = "High", .PaneGlow = 5.0f});
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping glowing pane test");
    }
    if (!Result->SupportsRayQuery) {
        SKIP("The device has no ray queries, so reflections show only what is on the screen");
    }
    test::SaveTestImage("screen_reflections_glowing_pane", Result->Image);
    CHECK(Result->ScreenReflectionsRendered);
    CHECK(Result->ValidationErrorCount == 0u);

    const i32 Pane = RedAt(Result->Image, Result->Image.Width / 2u, Result->Image.Height / 4u);
    const i32 Brightest = FloorRed(Result->Image).Brightest;
    INFO("red of the pane " << Pane << ", of the brightest floor pixel " << Brightest);
    CHECK(Pane > 100);
    CHECK(Brightest < 10);
}

TEST_CASE("Thin rough bars reflect as much light as a rough floor", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    MirrorFloorOptions Options{
        .FloorRoughness = 0.7f,
        .CameraPitchDegrees = -45.0f,
        .WallHeightM = 80.0f,
        .Quality = "High",
        .CameraStepM = 0.01f
    };
    const std::optional<MirrorFloorResult> Floor = RenderMirrorFloor(Options);
    if (!Floor) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping thin bar reflection test");
    }
    if (!Floor->SupportsRayQuery) {
        SKIP("The device has no ray queries, so rough surfaces show only the reflection probes");
    }
    // A bar is about a pixel wide, so the other pixels of its two by two block show the floor below.
    Options.BarWidthM = 0.006f;
    Options.RoughLeftOfM = 20.0f;
    const MirrorFloorResult Bars = test::ValueOf(RenderMirrorFloor(Options));
    test::SaveTestImage("screen_reflections_thin_bars", Bars.Image);
    CHECK(Bars.ValidationErrorCount == 0u);

    // The bars cover a quarter of the picture.
    const double BarLight = MeanFloorRed(Bars.Image) / MeanFloorRed(Floor->Image);
    INFO("bars show " << BarLight << " of the light of the floor");
    CHECK(BarLight > 0.22);
}

TEST_CASE("A small light reflects without grain in thin rough bars", "[render][reflections][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // As the camera walks, a pixel shows a bar in one frame and the floor far below it in the next.
    const std::optional<MirrorFloorResult> Result = RenderMirrorFloor(
        {.FloorRoughness = 0.7f,
         .CameraPitchDegrees = -45.0f,
         .WallHeightM = 80.0f,
         .WallWidthM = 6.0f,
         .Quality = "High",
         .RoughLeftOfM = 20.0f,
         .CameraStepM = 0.003f,
         .BarWidthM = 0.006f}
    );
    if (!Result) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping thin bar grain test");
    }
    if (!Result->SupportsRayQuery) {
        SKIP("The device has no ray queries, so rough surfaces show only the reflection probes");
    }
    test::SaveTestImage("screen_reflections_thin_bars_grain", Result->Image);
    CHECK(Result->ValidationErrorCount == 0u);

    const double Grain = GrainAlongBars(Result->Image);
    INFO("grain " << Grain << ", mean red " << MeanFloorRed(Result->Image));
    CHECK(MeanFloorRed(Result->Image) > 5.0);
    CHECK(Grain < 0.16);
}
#endif

TEST_CASE("Render tuning applies screen-space reflection settings", "[render][runtime][reflections]") {
    world::World Target;
    Target.RegisterTuning<render_extract::RenderTuningParams>();
    REQUIRE(Target.PatchTuning(
        "render",
        core::Json{
            {"screen_reflection_quality", "High"},
            {"screen_reflection_max_roughness", 0.4},
            {"screen_reflection_max_distance_m", 12.0},
            {"screen_reflection_thickness_m", 0.3},
        }
    ));
    render::RenderPostProcessSettings Applied{};
    Target.GetTuning<render_extract::RenderTuningParams>().ApplyTo(Applied);
    CHECK(Applied.ScreenReflections.Quality == render::ScreenReflectionQuality::High);
    CHECK(Applied.ScreenReflections.MaxRoughness == 0.4f);
    CHECK(Applied.ScreenReflections.MaxDistanceM == 12.0f);
    CHECK(Applied.ScreenReflections.ThicknessM == 0.3f);

    CHECK_FALSE(Target.PatchTuning("render", core::Json{{"screen_reflection_quality", "Ultra"}}));
    CHECK_FALSE(Target.PatchTuning("render", core::Json{{"screen_reflection_max_roughness", 1.5}}));
}
