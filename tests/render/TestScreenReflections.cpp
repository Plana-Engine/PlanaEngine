#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/core/Json.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"

using namespace plana;

namespace {

// A red box standing on a wide gray floor, seen from above and in front: the floor in front of the box reflects it.
// Both use the built-in solid material (roughness 0.55).
[[nodiscard]] render::RenderScene MakeFloorScene(
    render::AntiAliasingMode AntiAliasing,
    render::ScreenReflectionQuality Quality,
    u32 VisualizationMode
) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.2, 3.5};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.45f, -1.0f});
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = AntiAliasing;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.VisualizationMode = VisualizationMode;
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

// Renders FrameCount frames of the scene (TAA needs one frame of history before reflections run) and captures the
// last one.
[[nodiscard]] render::ImageRgba8 RenderFloor(
    render::Renderer& TargetRenderer,
    const render::RenderScene& Scene,
    u32 FrameCount
) {
    for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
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
    const u32 Lit = static_cast<u32>(render::VisualizationMode::Lit);
    const u32 ReflectionsView = static_cast<u32>(render::VisualizationMode::ScreenReflections);

    // 1. Off: no reflection pass, and the prepass draws without the normal / roughness target.
    const render::ImageRgba8 Off = RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Taa, render::ScreenReflectionQuality::Off, Lit),
        3u
    );
    CHECK_FALSE(plana::test::GraphHasPass(TargetRenderer, "ScreenReflectionTracePass"));
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().ScreenReflectionsRendered);

    // 2. Without TAA there is no history to read: nothing runs.
    (void)RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Fxaa, render::ScreenReflectionQuality::Medium, Lit),
        3u
    );
    CHECK_FALSE(plana::test::GraphHasPass(TargetRenderer, "ScreenReflectionTracePass"));
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().ScreenReflectionsRendered);

    // 3. TAA: the first frame after the switch has no history yet, later frames trace and resolve.
    (void)RenderFloor(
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
    (void)test::SaveTestImage("screen_reflections_off", Off);
    (void)test::SaveTestImage("screen_reflections_on", On);
    const render::ImageDiffResult Diff = render::CompareGoldenImage(On, Off);
    INFO("Reflections RMSE=" << Diff.Rmse << " MaxDelta=" << static_cast<i32>(Diff.MaxChannelDelta));
    CHECK(Diff.MaxChannelDelta > 8u);

    // 4. The visualization mode shows where rays hit: the floor around the box, not the whole screen.
    const render::ImageRgba8 Hits = RenderFloor(
        TargetRenderer,
        MakeFloorScene(render::AntiAliasingMode::Taa, render::ScreenReflectionQuality::Medium, ReflectionsView),
        4u
    );
    (void)test::SaveTestImage("screen_reflections_hits", Hits);
    const double HitShare = LitShare(Hits);
    INFO("reflection hit share " << HitShare);
    CHECK(HitShare > 0.01);
    CHECK(HitShare < 0.9);

    // 5. High traces at full resolution.
    (void)RenderFloor(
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

TEST_CASE("Render tuning applies screen-space reflection settings", "[render][runtime][reflections]") {
    runtime::RenderTuningStore Render;
    REQUIRE(Render.PatchFromJson(
        core::Json{
            {"screen_reflection_max_roughness", 0.4},
            {"screen_reflection_max_distance_m", 12.0},
            {"screen_reflection_thickness_m", 0.3},
        }
    ));
    // The tier's ray budget and the look's values fill one settings struct, in either order.
    runtime::RenderQualityTuningStore Quality;
    REQUIRE(Quality.PatchFromJson(core::Json{{"screen_reflection_quality", "High"}}));
    render::RenderPostProcessSettings Applied{};
    Quality.GetProfile(runtime::RenderQualityProfileName(runtime::RenderQuality::High)).ApplyTo(Applied);
    Render.GetParams().ApplyTo(Applied);
    CHECK(Applied.ScreenReflections.Quality == render::ScreenReflectionQuality::High);
    CHECK(Applied.ScreenReflections.MaxRoughness == 0.4f);
    CHECK(Applied.ScreenReflections.MaxDistanceM == 12.0f);
    CHECK(Applied.ScreenReflections.ThicknessM == 0.3f);

    CHECK_FALSE(Quality.PatchFromJson(core::Json{{"screen_reflection_quality", "Ultra"}}));
    CHECK_FALSE(Render.PatchFromJson(core::Json{{"screen_reflection_quality", "High"}}));
    CHECK_FALSE(Render.PatchFromJson(core::Json{{"screen_reflection_max_roughness", 1.5}}));
}
