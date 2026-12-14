#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/PakFile.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Look-dev scenes (docs/LOOKDEV.md): every lighting preset holds the same four shot
// cameras, and each preset's exposure keeps the frame readable. Two shots are also the general lighting / shading
// goldens (PBR kit + toon character + CSM by day, toon face under a shadowed key spot at night); goldens that guard one
// feature (volumetric beams, camera cuts, agent capture, RHI basics) stay with their own scenes.

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeLookDevConfig(std::string_view Preset, u32 Width, u32 Height) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-lookdev-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/lookdev_" + std::string(Preset) + ".scene.json";
    Config.Window.Width = Width;
    Config.Window.Height = Height;
    return Config;
}

constexpr std::array<std::string_view, 3> Presets = {"day", "night", "indoor"};
constexpr std::array<std::string_view, 5> Shots = {"Shot_Medium", "Shot_Full", "Shot_Face", "Shot_Feet", "Shot_Kit"};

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

void MakeActive(world::World& World, std::string_view Shot) {
    for (const std::string_view Name : Shots) {
        auto* Camera = World.TryGet<world::CameraComponent>(World.FindEntityByName(Name));
        REQUIRE(Camera != nullptr);
        Camera->IsActive = (Name == Shot);
    }
}

}  // namespace

TEST_CASE("Look-dev presets share the shot cameras and keep every shot exposed", "[render][lookdev]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    for (const std::string_view Preset : Presets) {
        DYNAMIC_SECTION("Preset " << Preset) {
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeLookDevConfig(Preset, 160, 90))) {
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev scene test");
            }
            REQUIRE(Engine.StepFrames(2) == 2ULL);
            world::World& World = Engine.GetWorld();

            // Exactly one active camera (Shot_Medium), so opening the scene in a window starts on the medium shot.
            u32 ActiveCount = 0;
            for (const std::string_view Name : Shots) {
                const auto* Camera = World.TryGet<world::CameraComponent>(World.FindEntityByName(Name));
                REQUIRE(Camera != nullptr);
                ActiveCount += Camera->IsActive ? 1u : 0u;
            }
            CHECK(ActiveCount == 1u);
            CHECK(World.FindEntityByName("LookDevKit").IsValid());
            CHECK(World.FindEntityByName("Character").IsValid());

            for (const std::string_view Shot : Shots) {
                INFO("Shot " << Shot);
                MakeActive(World, Shot);
                render::ImageRgba8 Image{};
                REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
                // Neither black nor blown out: the preset's EV100 matches its key light.
                const f64 Mean = MeanLuminance(Image);
                CHECK(Mean > 0.04);
                CHECK(Mean < 0.85);
                if (Shot == "Shot_Medium" || Shot == "Shot_Full" || Shot == "Shot_Face") {
                    CHECK(Engine.GetRenderer()->GetLastFrameStats().ToonInstances > 0u);
                }
            }
            CHECK(Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
        }
    }
}

TEST_CASE("Look-dev lighting and shading golden images", "[render][lookdev][golden]") {
    struct GoldenShot {
        std::string_view Preset;
        std::string_view Shot;
        std::string_view Golden;
    };
    static constexpr std::array<GoldenShot, 2> Goldens = {{
        {.Preset = "day", .Shot = "Shot_Medium", .Golden = "lookdev_day_medium_320x240.png"},
        {.Preset = "night", .Shot = "Shot_Face", .Golden = "lookdev_night_face_320x240.png"},
    }};
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    for (const GoldenShot& Item : Goldens) {
        DYNAMIC_SECTION("Golden " << Item.Golden) {
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeLookDevConfig(Item.Preset, 320, 240))) {
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev goldens");
            }
            test::TurnOffAntiAliasingForGolden(Engine);
            MakeActive(Engine.GetWorld(), Item.Shot);
            // Fixed tick count: the idle pose and SpringBone state are deterministic, auto exposure settles.
            REQUIRE(Engine.StepFrames(8) == 8ULL);
            render::Renderer* TargetRenderer = Engine.GetRenderer();
            REQUIRE(TargetRenderer != nullptr);
            CHECK(TargetRenderer->GetLastFrameStats().ToonInstances > 0u);
            CHECK(TargetRenderer->GetLastFrameStats().OutlineInstances > 0u);

            render::ImageRgba8 Captured{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            REQUIRE(Captured.Width == 320u);
            REQUIRE(Captured.Height == 240u);
            test::CheckGoldenImage(
                Item.Golden,
                Captured,
                TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer
            );
            const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
            CHECK(Value.ErrorCount == 0u);
            CHECK(Value.WarningCount == 0u);
            Engine.Shutdown();
        }
    }
}

// A game package reads its content from a .pak (plana_cooker --package): the same day golden, with the engine content
// and the cooked assets packed the way the package packs them. The .pak is mounted above every content folder before
// the scene opens, so the scene and the assets it loads come out of the .pak.
TEST_CASE("Look-dev day golden image with the content read from a .pak", "[render][lookdev][golden][pak]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::filesystem::path Content = test::GetContentDirectory();
    // Declared before Engine, which closes the .pak first; the folder goes away however the test ends.
    const test::ScopedTemporaryDirectory PakFolder("plana_lookdev_golden_pak");
    const std::filesystem::path PakPath = PakFolder.Path / "lookdev.pak";
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config = MakeLookDevConfig("day", 320, 240);
    Config.InitialScenePath.clear();
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the .pak look-dev golden");
    }
    const std::array<platform::PakSource, 2> Sources{{
        {.Alias = "engine", .Directory = Content.generic_string(), .SkipFolders = {"local", "cooked"}},
        {.Alias = "cooked", .Directory = (Content / "cooked").generic_string()},
    }};
    REQUIRE(platform::WritePakFile(PakPath.generic_string(), Sources));
    REQUIRE(Engine.GetVfs().MountPak(PakPath.generic_string(), 200));
    constexpr std::string_view Scene = "engine://scenes/lookdev_day.scene.json";
    // A file inside a .pak has no loose file: the scene resolves into the .pak, not the content folder.
    CHECK(Engine.GetVfs().ResolveReadPath(Scene).empty());
    REQUIRE(Engine.LoadScene(Scene));
    test::TurnOffAntiAliasingForGolden(Engine);
    MakeActive(Engine.GetWorld(), "Shot_Medium");
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK(TargetRenderer->GetLastFrameStats().ToonInstances > 0u);

    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    test::CheckGoldenImage(
        "lookdev_day_medium_320x240.png",
        Captured,
        TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer
    );
    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);
    Engine.Shutdown();
}

// The background PBR scene (lookdev_materials, no character): the cooked kit keeps its glTF material extensions and
// the cook.json detail normal, every shot is exposed, and the wet floor's clear coat takes screen-space reflections.
TEST_CASE("Look-dev materials scene shows the background PBR kit", "[render][lookdev]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeLookDevConfig("materials", 160, 90))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev materials scene test");
    }
    world::World& World = Engine.GetWorld();
    CHECK(World.FindEntityByName("MaterialKit").IsValid());
    CHECK(World.TryGet<world::ReflectionProbeComponent>(World.FindEntityByName("CourtyardProbe")) != nullptr);

    // Material 0 is Pbr_WetTile (scripts/generate_pbr_material_kit.py).
    asset::AssetManager& Assets = Engine.GetAssetManager();
    const asset::MaterialLease WetTileLease = Assets.LoadMaterialSync("engine://models/pbr_material_kit/mat_0");
    const asset::MaterialAssetPtr WetTile = Assets.GetMaterial(WetTileLease);
    REQUIRE(WetTile != nullptr);
    CHECK(WetTile->SourceName == "Pbr_WetTile");
    CHECK(WetTile->Description.ClearcoatFactor == 1.0f);
    CHECK_FALSE(WetTile->DetailNormalTexturePath.empty());

    constexpr std::array<std::string_view, 4> MaterialShots =
        {"Shot_Wide", "Shot_Floor", "Shot_Metals", "Shot_Specials"};
    const auto MakeShotActive = [&World, &MaterialShots](std::string_view Shot) {
        for (const std::string_view Name : MaterialShots) {
            auto* Camera = World.TryGet<world::CameraComponent>(World.FindEntityByName(Name));
            REQUIRE(Camera != nullptr);
            Camera->IsActive = (Name == Shot);
        }
    };
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    for (const std::string_view Shot : MaterialShots) {
        INFO("Shot " << Shot);
        MakeShotActive(Shot);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
        const f64 Mean = MeanLuminance(Image);
        CHECK(Mean > 0.04);
        CHECK(Mean < 0.85);
    }

    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Taa"}}));
    REQUIRE(Engine.PatchTuning("render", core::Json{{"screen_reflection_quality", "High"}}));
    MakeShotActive("Shot_Floor");
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(Engine.GetRenderer()->GetLastFrameStats().ScreenReflectionsRendered);
    CHECK(Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}

// Every other golden is drawn with anti-aliasing off; these two guard the anti-aliasing passes themselves, on the day
// medium shot (character outlines, PBR kit edges, thin shadow edges). TAA runs two full 8-sample jitter cycles before
// the capture, so its history is the same every run.
TEST_CASE("Anti-aliasing golden images (FXAA, TAA)", "[render][lookdev][golden][antialiasing]") {
    struct AntiAliasingShot {
        render::AntiAliasingMode Mode;
        std::string_view PassName;
        std::string_view Golden;
    };
    static constexpr std::array<AntiAliasingShot, 2> Goldens = {{
        {.Mode = render::AntiAliasingMode::Fxaa,
         .PassName = "FxaaPass",
         .Golden = "lookdev_day_medium_fxaa_320x240.png"},
        {.Mode = render::AntiAliasingMode::Taa,
         .PassName = "TaaResolvePass",
         .Golden = "lookdev_day_medium_taa_320x240.png"},
    }};
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    for (const AntiAliasingShot& Item : Goldens) {
        DYNAMIC_SECTION("Golden " << Item.Golden) {
            runtime::Runtime Engine;
            if (!Engine.Initialize(MakeLookDevConfig("day", 320, 240))) {
                PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping anti-aliasing goldens");
            }
            REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", core::EnumName(Item.Mode)}}));
            MakeActive(Engine.GetWorld(), "Shot_Medium");
            REQUIRE(Engine.StepFrames(16) == 16ULL);
            render::Renderer* TargetRenderer = Engine.GetRenderer();
            REQUIRE(TargetRenderer != nullptr);

            render::ImageRgba8 Captured{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            CHECK(test::GraphHasPass(*TargetRenderer, Item.PassName));
            test::CheckGoldenImage(
                Item.Golden,
                Captured,
                TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer
            );
            const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
            CHECK(Value.ErrorCount == 0u);
            CHECK(Value.WarningCount == 0u);
            Engine.Shutdown();
        }
    }
}
