#include <catch2/catch_test_macros.hpp>
#include <string_view>
#include <vector>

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
    auto CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{1.3, 6.0, 0.7};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-90.0f, 0.0f, 0.0f});
    World.Set(Camera, CameraTransform);

    const auto Capture = [&](std::string_view MaterialPath, f32 SizeM, f32 UvScale) {
        auto& Material = World.Get<world::MaterialOverrideComponent>(Floor);
        Material.MaterialAssetPath = core::MaterialPath(MaterialPath);
        Material.UvScale = core::Vec2{UvScale, UvScale};
        {
            auto Edited = World.Get<world::TransformComponent>(Floor);
            Edited.Scale = core::Vec3{SizeM, 1.0f, SizeM};
            World.Set(Floor, Edited);
        }
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };

    // The sandbox floor before the grid: 24 m wide, 12 checker repeats of 8 squares, so 4 squares per meter.
    const render::ImageRgba8 Checker24 = Capture(render::BuiltinCheckerMaterialPath, 24.0f, 12.0f);
    const render::ImageRgba8 Checker48 = Capture(render::BuiltinCheckerMaterialPath, 48.0f, 12.0f);
    const render::ImageRgba8 Grid24 = Capture(render::BuiltinGridMaterialPath, 24.0f, 4.0f);
    const render::ImageRgba8 Grid48 = Capture(render::BuiltinGridMaterialPath, 48.0f, 4.0f);
    const render::ImageRgba8 Grid16 = Capture(render::BuiltinGridMaterialPath, 16.0f, 4.0f);
    const render::ImageRgba8 GridHalfMeter = Capture(render::BuiltinGridMaterialPath, 24.0f, 2.0f);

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

    const rhi::ValidationStats Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    Engine.Shutdown();
}

TEST_CASE("The grid material looks the same 30 km from the world origin", "[render][grid]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-world-grid-far", "engine://scenes/default_sandbox.scene.json");
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping far world grid test");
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
    auto& Material = World.Get<world::MaterialOverrideComponent>(Floor);
    Material.MaterialAssetPath = core::MaterialPath(render::BuiltinGridMaterialPath);
    Material.UvScale = core::Vec2{4.0f, 4.0f};
    {
        auto Edited = World.Get<world::TransformComponent>(Floor);
        Edited.Scale = core::Vec3{400.0f, 1.0f, 400.0f};
        World.Set(Floor, Edited);
    }
    // Standing on the floor and looking along it, so the squares run from under the camera to the horizon.
    auto CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{0.37, 1.7, 0.61};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-12.0f, 30.0f, 0.0f});
    World.Set(Camera, CameraTransform);

    const auto Capture = [&] {
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };
    const render::ImageRgba8 AtOrigin = Capture();

    // Every top-level entity moves by a whole number of grid repeats, so only precision can change the picture.
    const core::DVec3 Far{30720.0, 0.0, -30720.0};
    std::vector<world::EntityId> Roots;
    World.Each<world::TransformComponent>([&](world::EntityId Entity, const world::TransformComponent& /*Transform*/) {
        if (!World.Has<world::ChildOfComponent>(Entity)) {
            Roots.push_back(Entity);
        }
    });
    for (const world::EntityId Entity : Roots) {
        auto Transform = World.Get<world::TransformComponent>(Entity);
        Transform.Position = Transform.Position.Translated(Far);
        Transform.MarkTeleported();
        World.Set(Entity, Transform);
    }
    const render::ImageRgba8 FarAway = Capture();

    const double Difference = plana::test::MeanAbsoluteDifference(AtOrigin, FarAway);
    INFO("origin vs 30 km: " << Difference);
    // Identical when the shaders see wrapped positions; 0.0024 when they added the camera's float world position.
    CHECK(Difference < 0.0005);

    const rhi::ValidationStats Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    Engine.Shutdown();
}
