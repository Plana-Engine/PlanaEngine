#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string_view>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

// A scene with one active camera at Height meters that the free-fly keys would move.
void WriteCameraScene(platform::VirtualFileSystem& Vfs, std::string_view Path, f64 Height) {
    world::World Scene;
    const world::EntityId Camera = Scene.Spawn("Camera");
    Scene.AddOrReplace<world::TransformComponent>(Camera).Position = core::WorldPosition64{1.0, Height, 3.0};
    Scene.AddOrReplace<world::CameraComponent>(Camera);
    Scene.AddOrReplace<world::FreeFlyCameraComponent>(Camera);
    REQUIRE(Vfs.WriteTextAtomic(Path, core::ToCanonicalJsonText(world::SceneSerializer::ToJson(Scene))));
}

f64 SceneCameraHeight(runtime::Runtime& Engine) {
    const world::EntityId Camera = world::ActiveCameraOf(std::as_const(Engine.GetWorld()));
    const auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(Camera);
    REQUIRE(Transform != nullptr);
    return Transform->Position.Y;
}

// Holds right mouse + E (fly up) for one frame.
void FlyUp(runtime::Runtime& Engine) {
    platform::InputFrame Frame{};
    Frame.SetKeyDown(platform::KeyCode::MouseRight, true);
    Frame.SetKeyDown(platform::KeyCode::KeyE, true);
    Engine.GetPlatform().InjectInput(Frame);
    REQUIRE(Engine.StepFrame());
}

}  // namespace

TEST_CASE(
    "The viewer camera flies apart from the scene and keeps its pose while the same scene reopens",
    "[runtime][camera]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_viewer_camera");
    std::filesystem::create_directories(Content.Path / "scenes");

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-viewer-camera");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    WriteCameraScene(Engine.GetVfs(), "engine://scenes/first.scene.json", 2.0);
    WriteCameraScene(Engine.GetVfs(), "engine://scenes/second.scene.json", 7.0);
    REQUIRE(Engine.LoadScene("engine://scenes/first.scene.json"));
    Engine.SetFreeCameraEnabled(true);
    Engine.SetViewerCameraEnabled(true);
    REQUIRE(Engine.StepFrame());

    // The first frame drawn places it where the scene's camera is.
    const render::RenderScene Placed = Engine.BuildWorldRenderScene();
    REQUIRE(Engine.GetViewerCameraInfo().Placed);
    CHECK(Engine.GetViewerCameraInfo().Position.Y == Catch::Approx(2.0));
    CHECK(Placed.Camera.WorldOrigin.Y == Catch::Approx(2.0));
    CHECK(Engine.Inspect()["viewer_camera"]["placed"].AsBool() == true);

    // The free-fly keys move the viewer, never the scene's FreeFlyCamera, and the frame is drawn from the viewer.
    FlyUp(Engine);
    const f64 FlownHeight = Engine.GetViewerCameraInfo().Position.Y;
    CHECK(FlownHeight > 2.0 + 1e-4);
    CHECK(SceneCameraHeight(Engine) == Catch::Approx(2.0));
    const render::RenderScene Flown = Engine.BuildWorldRenderScene();
    CHECK(Flown.Camera.WorldOrigin.Y == Catch::Approx(FlownHeight));
    CHECK(Flown.CameraCutKey == Placed.CameraCutKey);

    // Off (DevTools Play): the game camera draws again, as a cut, and the keys fly the FreeFlyCamera.
    Engine.SetViewerCameraEnabled(false);
    const render::RenderScene Game = Engine.BuildWorldRenderScene();
    CHECK(Game.Camera.WorldOrigin.Y == Catch::Approx(2.0));
    CHECK(Game.CameraCutKey != Placed.CameraCutKey);
    FlyUp(Engine);
    CHECK(SceneCameraHeight(Engine) > 2.0 + 1e-4);
    CHECK(Engine.GetViewerCameraInfo().Position.Y == Catch::Approx(FlownHeight));

    // Reopening the same scene (DevTools Stop) keeps the viewer's pose; another scene places it again.
    Engine.SetViewerCameraEnabled(true);
    REQUIRE(Engine.LoadScene("engine://scenes/first.scene.json"));
    CHECK(Engine.BuildWorldRenderScene().Camera.WorldOrigin.Y == Catch::Approx(FlownHeight));
    REQUIRE(Engine.LoadScene("engine://scenes/second.scene.json"));
    CHECK_FALSE(Engine.GetViewerCameraInfo().Placed);
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.BuildWorldRenderScene().Camera.WorldOrigin.Y == Catch::Approx(7.0));
    CHECK(Engine.GetViewerCameraInfo().Position.Y == Catch::Approx(7.0));
    Engine.Shutdown();
}

TEST_CASE("A FreeFlyCamera's own speed sets how far the free-fly keys move it", "[runtime][camera]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_free_fly_speed");
    std::filesystem::create_directories(Content.Path / "scenes");

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-free-fly-speed");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    WriteCameraScene(Engine.GetVfs(), "engine://scenes/camera.scene.json", 2.0);
    REQUIRE(Engine.LoadScene("engine://scenes/camera.scene.json"));
    Engine.SetFreeCameraEnabled(true);
    REQUIRE(Engine.StepFrame());

    const world::EntityId Camera = world::ActiveCameraOf(std::as_const(Engine.GetWorld()));
    auto* const Controls = Engine.GetWorld().TryGet<world::FreeFlyCameraComponent>(Camera);
    REQUIRE(Controls != nullptr);
    Controls->MoveSpeedMps = 0.0f;
    FlyUp(Engine);
    CHECK(SceneCameraHeight(Engine) == Catch::Approx(2.0));

    Controls->MoveSpeedMps = 8.0f;
    FlyUp(Engine);
    CHECK(SceneCameraHeight(Engine) > 2.0 + 1e-4);
    Engine.Shutdown();
}
