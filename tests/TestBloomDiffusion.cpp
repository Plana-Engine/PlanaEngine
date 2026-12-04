#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"

using namespace plana;

namespace {

[[nodiscard]] bool GraphHasPass(const render::Renderer& TargetRenderer, std::string_view PassName) {
    const nlohmann::json GraphJson = TargetRenderer.GetLastRenderGraph().Inspect();
    if (!GraphJson.contains("scheduled_passes")) {
        return false;
    }
    for (const auto& PassEntry : GraphJson["scheduled_passes"]) {
        if (PassEntry.contains("name") && PassEntry["name"].get<std::string>() == PassName) {
            return true;
        }
    }
    return false;
}

// A sunlit checkered cube 3 m in front of the camera, with bloom on.
[[nodiscard]] render::RenderScene MakeBloomScene(f32 DiffusionStrength) {
    render::RenderScene Scene{};
    Scene.UsePbrPipeline = true;
    Scene.Camera.WorldOrigin = core::WorldPos64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = true;
    Scene.PostProcess.Bloom.DiffusionStrength = DiffusionStrength;

    render::RenderObject Cube{};
    Cube.WorldPosition = core::WorldPos64{0.0, 0.0, -3.0};
    Cube.Rotation = glm::angleAxis(0.6f, core::Vec3{0.0f, 1.0f, 0.0f});
    Scene.Objects.push_back(Cube);
    return Scene;
}

[[nodiscard]] render::ImageRgba8 RenderBloomScene(render::Renderer& TargetRenderer, f32 DiffusionStrength) {
    TargetRenderer.SetRenderScene(MakeBloomScene(DiffusionStrength));
    REQUIRE(TargetRenderer.RenderFrame(true));
    REQUIRE(TargetRenderer.RenderFrame(true));
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(Image));
    return Image;
}

}  // namespace

TEST_CASE("Bloom diffusion adds a soft glow and never darkens the frame", "[render][bloom]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    if (!TargetRenderer.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping bloom diffusion test");
    }

    const render::ImageRgba8 Plain = RenderBloomScene(TargetRenderer, 0.0f);
    CHECK_FALSE(GraphHasPass(TargetRenderer, "BloomDiffusionPrefilterPass"));
    CHECK(TargetRenderer.GetLastFrameStats().BloomDiffusionMipsRendered == 0u);
    CHECK(TargetRenderer.GetLastFrameStats().BloomMipsRendered > 0u);

    const render::ImageRgba8 Diffused = RenderBloomScene(TargetRenderer, 0.5f);
    CHECK(GraphHasPass(TargetRenderer, "BloomDiffusionPrefilterPass"));
    CHECK(GraphHasPass(TargetRenderer, "BloomDiffusionUpsamplePass_0"));
    CHECK(TargetRenderer.GetLastFrameStats().BloomDiffusionMipsRendered > 1u);

    REQUIRE(Plain.IsValid());
    REQUIRE(Diffused.IsValid());
    REQUIRE(Plain.Pixels.size() == Diffused.Pixels.size());
    // Lighten-only: allow one step for frame-indexed dithering.
    usize DarkerChannels = 0;
    for (usize Index = 0; Index < Plain.Pixels.size(); Index += 4u) {
        for (usize Channel = 0; Channel < 3u; ++Channel) {
            if (static_cast<int>(Diffused.Pixels[Index + Channel]) + 1 <
                static_cast<int>(Plain.Pixels[Index + Channel])) {
                ++DarkerChannels;
            }
        }
    }
    CHECK(DarkerChannels == 0u);
    const render::ImageDiffResult Diff = render::CompareGoldenImage(Diffused, Plain);
    INFO("Diffusion RMSE=" << Diff.Rmse << " MaxDelta=" << static_cast<int>(Diff.MaxChannelDelta));
    CHECK(Diff.Rmse > 0.002);
    CHECK(Diff.MaxChannelDelta > 8u);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Post-process profiles validate and apply bloom diffusion settings", "[runtime][bloom]") {
    runtime::PostProcessLookStore Post;
    std::string Error;
    REQUIRE(Post.PatchFromJson(
        nlohmann::json{
            {"profiles",
             {{"dreamy",
               {{"bloom_enabled", true},
                {"bloom_diffusion_strength", 0.4},
                {"bloom_diffusion_scatter_fraction", 0.6}}}}}
        },
        Error
    ));
    CHECK(Post.GetProfile("default").BloomDiffusionStrength == 0.0f);

    render::RenderPostProcessSettings Applied{};
    Post.GetProfile("dreamy").ApplyTo(Applied);
    CHECK(Applied.Bloom.Enabled);
    CHECK(Applied.Bloom.DiffusionStrength == 0.4f);
    CHECK(Applied.Bloom.DiffusionScatterFraction == 0.6f);

    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"bloom_diffusion_strength", 1.5}}, Error));
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"bloom_diffusion_scatter_fraction", -0.1}}, Error));
}
