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
// cameras, and each preset's exposure keeps the frame readable. No golden images: the scenes exist for before/after
// comparisons made with scripts/lookdev_capture.py, not for CI pixel checks.

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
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
        world::CameraComponent* Cam = World.TryGet<world::CameraComponent>(World.FindEntityByName(Name));
        REQUIRE(Cam != nullptr);
        Cam->Primary = (Name == Shot);
    }
}

}  // namespace

TEST_CASE("Look-dev presets share the shot cameras and keep every shot exposed", "[render][lookdev]") {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    for (const std::string_view Preset : Presets) {
        DYNAMIC_SECTION("Preset " << Preset) {
            runtime::RuntimeConfig Cfg{};
            Cfg.InstanceName = "plana-lookdev-test";
            Cfg.Mode = runtime::RuntimeMode::Headless;
            Cfg.Graphics = runtime::GraphicsMode::Enabled;
            Cfg.EnableGpuValidation = true;
            Cfg.DemoScene = render::DemoSceneKind::WorldScene;
            Cfg.ContentRootDir = GetContentDir().string();
            Cfg.InitialScenePath = "engine://scenes/lookdev_" + std::string(Preset) + ".scene.json";
            Cfg.Window.Width = 160;
            Cfg.Window.Height = 90;

            runtime::Runtime Engine;
            if (!Engine.Initialize(Cfg)) {
                core::Logger::SetConsoleEnabled(PrevConsole);
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev scene test");
            }
            REQUIRE(Engine.StepFrames(2) == 2ULL);
            world::World& World = Engine.GetWorld();

            // Exactly one primary camera (Shot_Full), so opening the scene in a window starts on the full shot.
            u32 PrimaryCount = 0;
            for (const std::string_view Name : Shots) {
                const world::CameraComponent* Cam = World.TryGet<world::CameraComponent>(World.FindEntityByName(Name));
                REQUIRE(Cam != nullptr);
                PrimaryCount += Cam->Primary ? 1u : 0u;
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
    core::Logger::SetConsoleEnabled(PrevConsole);
}
