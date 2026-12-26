#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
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

namespace {

using namespace plana;

[[nodiscard]] std::string LookDevScenePath(std::string_view Preset) {
    return "engine://scenes/lookdev_" + std::string(Preset) + ".scene.json";
}

[[nodiscard]] runtime::RuntimeConfig MakeLookDevConfig(std::string_view Preset, u32 Width, u32 Height) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-lookdev-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Required;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = LookDevScenePath(Preset);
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

// How much the green of side-by-side pixels differs, 0-255: a measure of fine detail.
[[nodiscard]] f64 NeighborContrast(const render::ImageRgba8& Image) {
    f64 Sum = 0.0;
    for (usize Row = 0; Row < Image.Height; ++Row) {
        for (usize Column = 1; Column < Image.Width; ++Column) {
            const usize Pixel = ((Row * Image.Width) + Column) * 4;
            Sum += std::abs(static_cast<f64>(Image.Pixels[Pixel + 1]) - static_cast<f64>(Image.Pixels[Pixel - 3]));
        }
    }
    return Sum / static_cast<f64>(static_cast<usize>(Image.Width - 1u) * Image.Height);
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
    // One engine for all presets: a software driver compiles every shader again for each engine.
    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeLookDevConfig(Presets.front(), 160, 90))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev scene test");
    }

    for (const std::string_view Preset : Presets) {
        INFO("Preset " << Preset);
        REQUIRE(Engine.LoadScene(LookDevScenePath(Preset)));
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        world::World& World = Engine.GetWorld();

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
            const f64 Mean = MeanLuminance(Image);
            CHECK(Mean > 0.04);
            CHECK(Mean < 0.85);
            if (Shot == "Shot_Medium" || Shot == "Shot_Full" || Shot == "Shot_Face") {
                CHECK(Engine.TryGetRenderer()->GetLastFrameStats().ToonInstances > 0u);
            }
        }
        CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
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
            REQUIRE(Engine.StepFrames(8) == 8ULL);
            render::Renderer* TargetRenderer = Engine.TryGetRenderer();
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

TEST_CASE("Look-dev day golden image with the content read from a .pak", "[render][lookdev][golden][pak]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::filesystem::path Content = test::GetContentDirectory();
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
    CHECK_FALSE(Engine.GetVfs().FindLooseFile(Scene).has_value());
    REQUIRE(Engine.LoadScene(Scene));
    test::TurnOffAntiAliasingForGolden(Engine);
    MakeActive(Engine.GetWorld(), "Shot_Medium");
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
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

TEST_CASE("Look-dev materials scene shows the background PBR kit", "[render][lookdev]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeLookDevConfig("materials", 160, 90))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping look-dev materials scene test");
    }
    world::World& World = Engine.GetWorld();
    CHECK(World.FindEntityByName("MaterialKit").IsValid());
    CHECK(World.TryGet<world::ReflectionProbeComponent>(World.FindEntityByName("CourtyardProbe")) != nullptr);

    asset::AssetManager& Assets = Engine.GetAssetManager();
    const asset::MaterialLease WetTileLease =
        Assets.LoadMaterialSync("engine://models/pbr_material_kit/pbr_material_kit.gltf/mat_0");
    const asset::MaterialAssetPtr WetTile = Assets.GetMaterial(WetTileLease.Get());
    REQUIRE(WetTile != nullptr);
    CHECK(WetTile->SourceName == "Pbr_WetTile");
    CHECK(WetTile->Description.ClearcoatFactor == 1.0f);
    CHECK_FALSE(WetTile->TexturePaths[asset::MaterialTextureSlot::DetailNormal].empty());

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
    CHECK(Engine.TryGetRenderer()->GetLastFrameStats().ScreenReflectionsRendered);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE("A light below a floor does not light the bumps of its normal map", "[render][lookdev][lights]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeLookDevConfig("materials", 320, 180))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping bump shadowing test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    world::World& World = Engine.GetWorld();
    World.TryGet<world::CameraComponent>(World.FindEntityByName("Shot_Wide"))->IsActive = false;
    World.TryGet<world::CameraComponent>(World.FindEntityByName("Shot_Floor"))->IsActive = true;

    World.Each<world::DirectionalLightComponent>([](world::EntityId, world::DirectionalLightComponent& Sun) {
        Sun.IlluminanceLux = 0.0f;
    });

    // The wet tiles are at height zero, and the light moves from below them to above them.
    const world::EntityId Lamp = World.Spawn("Lamp");
    const auto CaptureWithLampAt = [&](f64 Height, f32 IntensityLm) {
        World.AddOrReplace<world::TransformComponent>(
            Lamp,
            world::TransformComponent{.Position = core::WorldPosition64{1.5, Height, -1.4}}
        );
        World.AddOrReplace<world::PointLightComponent>(
            Lamp,
            world::PointLightComponent{.IntensityLm = IntensityLm, .RangeM = 6.0f}
        );
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image));
        return Image;
    };
    constexpr f32 IntensityLm = 400000.0f;
    const render::ImageRgba8 Off = CaptureWithLampAt(-0.08, 0.0f);
    const render::ImageRgba8 Below = CaptureWithLampAt(-0.08, IntensityLm);
    const render::ImageRgba8 Above = CaptureWithLampAt(0.08, IntensityLm);
    test::SaveTestImage("bump_shadowing_off", Off);
    test::SaveTestImage("bump_shadowing_below", Below);
    test::SaveTestImage("bump_shadowing_above", Above);

    // The bottom of the picture shows nothing but floor.
    const f64 OffFloor = test::MeanLuma(Off, 0, 140, 320, 180);
    const f64 BelowFloor = test::MeanLuma(Below, 0, 140, 320, 180);
    const f64 AboveFloor = test::MeanLuma(Above, 0, 140, 320, 180);
    INFO("floor without the lamp " << OffFloor << ", below " << BelowFloor << ", above " << AboveFloor);
    CHECK(BelowFloor < OffFloor + 0.004);
    CHECK(AboveFloor > OffFloor + 0.02);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE("TAA keeps the detail of a moving view and sharpens no still", "[render][lookdev][antialiasing]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeLookDevConfig("day", 320, 240))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping moving anti-aliasing");
    }
    world::World& World = Engine.GetWorld();
    MakeActive(World, "Shot_Medium");
    const world::EntityId Camera = World.FindEntityByName("Shot_Medium");
    REQUIRE(Camera.IsValid());
    const auto Start = World.Get<world::TransformComponent>(Camera);

    const auto Capture = [&](f64 Sharpness, f64 MetersPerFrame) {
        REQUIRE(Engine.PatchTuning(
            "render",
            core::Json{
                {"anti_aliasing", "Taa"},
                {"auto_exposure_enabled", false},
                {"advanced_taa_motion_sharpen_strength", Sharpness}
            }
        ));
        render::ImageRgba8 Image{};
        constexpr plana::i32 FrameCount = 24;
        for (plana::i32 Frame = 0; Frame < FrameCount; ++Frame) {
            auto Transform = Start;
            Transform.Position.X += MetersPerFrame * (Frame - FrameCount + 1);
            World.Set(Camera, Transform);
            REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        }
        return Image;
    };
    const f64 Still = NeighborContrast(Capture(0.0, 0.0));
    CHECK(std::abs(NeighborContrast(Capture(0.35, 0.0)) / Still - 1.0) < 0.01);
    const f64 Moving = NeighborContrast(Capture(0.0, 0.004)) / Still;
    const f64 MovingSharpened = NeighborContrast(Capture(0.35, 0.004)) / Still;
    INFO("moving " << Moving << ", sharpened " << MovingSharpened);
    CHECK(MovingSharpened > Moving + 0.03);
    CHECK(MovingSharpened < 1.1);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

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
            render::Renderer* TargetRenderer = Engine.TryGetRenderer();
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
