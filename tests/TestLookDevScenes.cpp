#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Look-dev scenes (scripts/build_lookdev_scenes.py, docs/LOOKDEV.md): every lighting preset holds the same four shot
// cameras, and each preset's exposure keeps the frame readable. Two shots are also the general lighting / shading
// goldens (PBR kit + toon character + CSM by day, toon face under a shadowed key spot at night); goldens that guard one
// feature (volumetric beams, camera cuts, agent capture, RHI basics) stay with their own scenes.

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] std::filesystem::path GetGoldenDirectory() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeLookDevConfig(std::string_view Preset, u32 Width, u32 Height) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-lookdev-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_" + std::string(Preset) + ".scene.json";
    Config.Window.Width = Width;
    Config.Window.Height = Height;
    return Config;
}

constexpr std::array<std::string_view, 3> Presets = {"day", "night", "indoor"};
constexpr std::array<std::string_view, 4> Shots = {"Shot_Full", "Shot_Face", "Shot_Feet", "Shot_Kit"};

[[nodiscard]] f64 MeanLuminance(const render::ImageRgba8& Image) {
    f64 Sum = 0.0;
    const usize PixelCount = static_cast<usize>(Image.Width) * Image.Height;
    for (usize Px = 0; Px < PixelCount; ++Px) {
        const f64 R = static_cast<f64>(Image.Pixels[Px * 4]);
        const f64 G = static_cast<f64>(Image.Pixels[(Px * 4) + 1]);
        const f64 B = static_cast<f64>(Image.Pixels[(Px * 4) + 2]);
        Sum += ((0.2126 * R) + (0.7152 * G) + (0.0722 * B)) / 255.0;
    }
    return PixelCount > 0 ? Sum / static_cast<f64>(PixelCount) : 0.0;
}

void MakePrimary(world::World& World, std::string_view Shot) {
    for (const std::string_view Name : Shots) {
        auto* Camera = World.TryGet<world::CameraComponent>(World.FindEntityByName(Name));
        REQUIRE(Camera != nullptr);
        Camera->Primary = (Name == Shot);
    }
}

}  // namespace

TEST_CASE("Look-dev presets share the shot cameras and keep every shot exposed", "[render][lookdev]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    for (const std::string_view Preset : Presets) {
        DYNAMIC_SECTION("Preset " << Preset) {
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeLookDevConfig(Preset, 160, 90))) {
                core::Logger::SetConsoleEnabled(PreviousConsole);
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev scene test");
            }
            REQUIRE(Engine.StepFrames(2) == 2ULL);
            world::World& World = Engine.GetWorld();

            // Exactly one primary camera (Shot_Full), so opening the scene in a window starts on the full shot.
            u32 PrimaryCount = 0;
            for (const std::string_view Name : Shots) {
                const auto* Camera = World.TryGet<world::CameraComponent>(World.FindEntityByName(Name));
                REQUIRE(Camera != nullptr);
                PrimaryCount += Camera->Primary ? 1u : 0u;
            }
            CHECK(PrimaryCount == 1u);
            CHECK(World.FindEntityByName("LookDevKit").IsValid());
            CHECK(World.FindEntityByName("Character").IsValid());

            for (const std::string_view Shot : Shots) {
                INFO("Shot " << Shot);
                MakePrimary(World, Shot);
                render::ImageRgba8 Image{};
                REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
                // Neither black nor blown out: the preset's EV100 matches its key light
                // (scripts/build_lookdev_scenes.py).
                const f64 Mean = MeanLuminance(Image);
                CHECK(Mean > 0.04);
                CHECK(Mean < 0.85);
                if (Shot == "Shot_Full" || Shot == "Shot_Face") {
                    CHECK(Engine.GetRenderer()->GetLastFrameStats().ToonInstances > 0u);
                }
            }
            CHECK(Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
        }
    }
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Look-dev lighting and shading golden images", "[render][lookdev][golden]") {
    struct GoldenShot {
        std::string_view Preset;
        std::string_view Shot;
        std::string_view Golden;
    };
    static constexpr std::array<GoldenShot, 2> Goldens = {{
        {.Preset = "day", .Shot = "Shot_Full", .Golden = "lookdev_day_full_320x240.png"},
        {.Preset = "night", .Shot = "Shot_Face", .Golden = "lookdev_night_face_320x240.png"},
    }};
    const bool Capture = test::IsGoldenCaptureRequested();
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    for (const GoldenShot& Item : Goldens) {
        DYNAMIC_SECTION("Golden " << Item.Golden) {
            const std::filesystem::path GoldenPath = GetGoldenDirectory() / Item.Golden;
            const bool Exists = std::filesystem::exists(GoldenPath);
            if (!Exists && !Capture) {
                core::Logger::SetConsoleEnabled(PreviousConsole);
                SKIP("Golden not captured yet (set PLANA_CAPTURE_GOLDENS=1 on the reference PC): " << Item.Golden);
            }
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeLookDevConfig(Item.Preset, 320, 240))) {
                core::Logger::SetConsoleEnabled(PreviousConsole);
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev goldens");
            }
            MakePrimary(Engine.GetWorld(), Item.Shot);
            // Fixed tick count: the idle pose and SpringBone state are deterministic, TAA / AO history settles.
            REQUIRE(Engine.StepFrames(8) == 8ULL);
            render::Renderer* TargetRenderer = Engine.GetRenderer();
            REQUIRE(TargetRenderer != nullptr);
            CHECK(TargetRenderer->GetLastFrameStats().ToonInstances > 0u);
            CHECK(TargetRenderer->GetLastFrameStats().OutlineInstances > 0u);

            render::ImageRgba8 Captured{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            REQUIRE(Captured.Width == 320u);
            REQUIRE(Captured.Height == 240u);
            if (!Exists) {
                REQUIRE(render::SavePng(GoldenPath.string(), Captured));
            } else {
                render::ImageRgba8 Expected{};
                REQUIRE(render::LoadPng(GoldenPath.string(), Expected));
                render::GoldenDiffThresholds Thresholds{};
                Thresholds.MaxRmse = 0.03;
                Thresholds.MinSsim = TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer ? 0.94 : 0.96;
                const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
                INFO(Item.Golden << " RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
                CHECK(Diff.Passed);
            }
            const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
            CHECK(Value.ErrorCount == 0u);
            CHECK(Value.WarningCount == 0u);
            Engine.Shutdown();
        }
    }
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
