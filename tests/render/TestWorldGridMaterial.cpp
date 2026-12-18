#include <catch2/catch_test_macros.hpp>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct FloorLook {
    std::string_view MaterialPath;
    f32 SizeM = 24.0f;
    f32 UvScale = 1.0f;
};

}  // namespace

TEST_CASE("The grid material keeps its square size in meters whatever the floor's scale", "[render][grid]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-world-grid", "engine://scenes/default_sandbox.scene.json");
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping world grid material test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    world::World& World = Engine.GetWorld();
    REQUIRE(World.Despawn(World.FindEntityByName("CenterBox")));
    REQUIRE(World.Despawn(World.FindEntityByName("HeroSphere")));
    const world::EntityId Floor = World.FindEntityByName("GroundPlane");
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Floor.IsValid());
    REQUIRE(Camera.IsValid());

    // Looking straight down from off the world origin, so a grid tied to the camera instead of the world would show.
    auto& CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{1.3, 6.0, 0.7};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-90.0f, 0.0f, 0.0f});

    const auto Capture = [&](const FloorLook& Look) {
        auto& Material = World.Get<world::MaterialOverrideComponent>(Floor);
        Material.MaterialAssetPath = core::MaterialPath(Look.MaterialPath);
        Material.UvScale = core::Vec2{Look.UvScale, Look.UvScale};
        World.Get<world::TransformComponent>(Floor).Scale = core::Vec3{Look.SizeM, 1.0f, Look.SizeM};
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };

    // The sandbox floor before the grid: 24 m wide, 12 checker repeats of 8 squares, so 4 squares per meter.
    const render::ImageRgba8 Checker24 = Capture({render::BuiltinCheckerMaterialPath, 24.0f, 12.0f});
    const render::ImageRgba8 Checker48 = Capture({render::BuiltinCheckerMaterialPath, 48.0f, 12.0f});
    const render::ImageRgba8 Grid24 = Capture({render::BuiltinGridMaterialPath, 24.0f, 4.0f});
    const render::ImageRgba8 Grid48 = Capture({render::BuiltinGridMaterialPath, 48.0f, 4.0f});
    const render::ImageRgba8 Grid16 = Capture({render::BuiltinGridMaterialPath, 16.0f, 4.0f});
    const render::ImageRgba8 GridHalfMeter = Capture({render::BuiltinGridMaterialPath, 24.0f, 2.0f});

    const double CheckerScaled = plana::test::MeanAbsoluteDifference(Checker24, Checker48);
    const double GridScaledUp = plana::test::MeanAbsoluteDifference(Grid24, Grid48);
    const double GridScaledDown = plana::test::MeanAbsoluteDifference(Grid24, Grid16);
    const double GridVsChecker = plana::test::MeanAbsoluteDifference(Grid24, Checker24);
    const double GridDensity = plana::test::MeanAbsoluteDifference(Grid24, GridHalfMeter);
    INFO("checker scaled: " << CheckerScaled);
    INFO("grid scaled up: " << GridScaledUp << ", down: " << GridScaledDown);
    INFO("grid vs checker: " << GridVsChecker << ", grid density: " << GridDensity);
    // Scaling a checker floor stretches its squares; the grid stays put.
    CHECK(CheckerScaled > 0.02);
    CHECK(GridScaledUp < 0.002);
    CHECK(GridScaledDown < 0.002);
    // A centered floor converted at its square density draws the checker it had before.
    CHECK(GridVsChecker < 0.002);
    // The UV scale still sets the squares per meter.
    CHECK(GridDensity > 0.02);

    const rhi::ValidationStats Validation = Engine.GetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    Engine.Shutdown();
}
