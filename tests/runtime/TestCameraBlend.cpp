#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr f64 FrameSec = 1.0 / 60.0;
constexpr f32 BlendSec = 0.5f;

struct TwoCameras {
    world::EntityId From{};
    world::EntityId To{};
};

[[nodiscard]] TwoCameras SpawnTwoCameras(runtime::Runtime& Engine, f32 BlendInSec) {
    world::World& World = Engine.GetWorld();
    TwoCameras Cameras{};
    Cameras.From = World.Spawn("FromCamera");
    World.AddOrReplace<world::TransformComponent>(
        Cameras.From,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.5, 4.0}}
    );
    World.AddOrReplace<world::CameraComponent>(Cameras.From);
    World.AddOrReplace<world::ProjectionComponent>(Cameras.From).FovYDeg = core::Degrees{50.0f};
    Cameras.To = World.Spawn("ToCamera");
    World.AddOrReplace<world::TransformComponent>(
        Cameras.To,
        world::TransformComponent{.Position = core::WorldPosition64{10.0, 1.5, 4.0}}
    );
    auto& To = World.AddOrReplace<world::CameraComponent>(Cameras.To);
    To.IsActive = false;
    To.Order = 1;
    To.BlendInSec = BlendInSec;
    World.AddOrReplace<world::ProjectionComponent>(Cameras.To).FovYDeg = core::Degrees{90.0f};
    return Cameras;
}

[[nodiscard]] render::RenderScene Draw(runtime::Runtime& Engine) {
    return Engine.BuildWorldRenderScene({.InterpolateBetweenTicks = true});
}

}  // namespace

TEST_CASE("A camera with BlendInSec eases the view in when it becomes active", "[runtime][camera]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-blend");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const TwoCameras Cameras = SpawnTwoCameras(Engine, BlendSec);
    REQUIRE(Engine.StepFrames(3) == 3);
    const render::RenderScene Before = Draw(Engine);
    CHECK(Before.Camera.WorldOrigin.X == 0.0);

    Engine.GetWorld().Get<world::CameraComponent>(Cameras.To).IsActive = true;
    std::vector<f64> DrawnX;
    std::vector<f32> DrawnFov;
    bool KeptHistory = true;
    const u32 BlendFrames = static_cast<u32>(static_cast<f64>(BlendSec) / FrameSec);
    for (u32 Frame = 0; Frame < BlendFrames + 2u; ++Frame) {
        REQUIRE(Engine.StepFrame());
        const render::RenderScene Drawn = Draw(Engine);
        DrawnX.push_back(Drawn.Camera.WorldOrigin.X);
        DrawnFov.push_back(Drawn.Camera.FovYRadians);
        KeptHistory = KeptHistory && Drawn.CameraCutKey == Before.CameraCutKey;
    }
    CHECK(KeptHistory);
    CHECK(DrawnX.front() < 1.0);
    for (usize Index = 1; Index < DrawnX.size(); ++Index) {
        INFO("frame " << Index);
        CHECK(DrawnX[Index] >= DrawnX[Index - 1]);
        CHECK(DrawnFov[Index] >= DrawnFov[Index - 1]);
    }
    const usize Middle = BlendFrames / 2u;
    CHECK(DrawnX[Middle] > 3.0);
    CHECK(DrawnX[Middle] < 7.0);
    CHECK(DrawnX.back() == 10.0);
    CHECK(DrawnFov.back() == Catch::Approx(core::ToRadians(core::Degrees{90.0f}).Value));

    SECTION("Switching back cuts, because the first camera has no blend") {
        Engine.GetWorld().Get<world::CameraComponent>(Cameras.To).IsActive = false;
        REQUIRE(Engine.StepFrame());
        const render::RenderScene Drawn = Draw(Engine);
        CHECK(Drawn.Camera.WorldOrigin.X == 0.0);
        CHECK(Drawn.CameraCutKey != Before.CameraCutKey);
    }

    Engine.Shutdown();
}

TEST_CASE("A camera without BlendInSec cuts at once and resets the view history", "[runtime][camera]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-cut");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const TwoCameras Cameras = SpawnTwoCameras(Engine, 0.0f);
    REQUIRE(Engine.StepFrames(3) == 3);
    const render::RenderScene Before = Draw(Engine);

    Engine.GetWorld().Get<world::CameraComponent>(Cameras.To).IsActive = true;
    REQUIRE(Engine.StepFrame());
    const render::RenderScene After = Draw(Engine);
    CHECK(After.Camera.WorldOrigin.X == 10.0);
    CHECK(After.CameraCutKey != Before.CameraCutKey);
    Engine.Shutdown();
}

TEST_CASE("A camera blend holds while the simulation is paused", "[runtime][camera]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-blend-paused");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const TwoCameras Cameras = SpawnTwoCameras(Engine, BlendSec);
    REQUIRE(Engine.StepFrames(3) == 3);

    Engine.GetWorld().Get<world::CameraComponent>(Cameras.To).IsActive = true;
    REQUIRE(Engine.StepFrames(5) == 5);
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrame());
    const f64 PausedX = Draw(Engine).Camera.WorldOrigin.X;
    CHECK(PausedX > 0.0);
    CHECK(PausedX < 10.0);
    REQUIRE(Engine.StepFrames(30) == 30);
    CHECK(Draw(Engine).Camera.WorldOrigin.X == PausedX);
    Engine.Shutdown();
}

TEST_CASE("The drawn camera carries the active camera's projection kind and view height", "[runtime][camera]") {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-projection-kind");
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const TwoCameras Cameras = SpawnTwoCameras(Engine, 0.0f);
    auto& Orthographic = Engine.GetWorld().Get<world::ProjectionComponent>(Cameras.To);
    Orthographic.Kind = world::ProjectionKind::Orthographic;
    Orthographic.OrthographicHeightM = 8.0f;
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK_FALSE(Draw(Engine).Camera.Orthographic);

    Engine.GetWorld().Get<world::CameraComponent>(Cameras.To).IsActive = true;
    REQUIRE(Engine.StepFrame());
    const render::RenderScene Drawn = Draw(Engine);
    CHECK(Drawn.Camera.Orthographic);
    CHECK(Drawn.Camera.OrthographicHeight == 8.0f);
}

TEST_CASE("A loaded scene shows its camera at once, whatever its BlendInSec", "[runtime][camera][scene]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Root("plana_camera_scene_load");
    std::filesystem::create_directories(Root.Path / "scenes");
    std::ofstream(Root.Path / "scenes" / "one.scene.json") << R"({"schema_version": 5, "scene_name": "one",
        "entities": [{"name": "Cam", "components": {
            "Transform": {"position": [10, 1.5, 4]}, "Projection": {}, "Camera": {"blend_in_sec": 1.0}}}]})";
    constexpr const char* ScenePath = "game://scenes/one.scene.json";
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-scene-load", ScenePath);
    Config.GameContentRootDirectory = Root.Path.generic_string();
    Config.DeterministicFrameDeltaSec = FrameSec;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    REQUIRE(Engine.StepFrames(3) == 3u);
    const world::EntityId Camera = World.FindEntityByName("Cam");
    auto Moved = World.Get<world::TransformComponent>(Camera);
    Moved.Position.X = -50.0;
    World.Set(Camera, Moved);
    REQUIRE(Engine.StepFrames(3) == 3u);
    const render::RenderScene Before = Draw(Engine);
    REQUIRE(Before.Camera.WorldOrigin.X == -50.0);

    REQUIRE(Engine.LoadScene(ScenePath));
    REQUIRE(Engine.StepFrame());
    const render::RenderScene After = Draw(Engine);
    CHECK(After.Camera.WorldOrigin.X == 10.0);
    CHECK(After.CameraCutKey != Before.CameraCutKey);
}
