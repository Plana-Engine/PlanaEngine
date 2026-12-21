#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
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

void WriteCameraScene(platform::VirtualFileSystem& Vfs, std::string_view Path, f64 Height) {
    world::World Scene;
    const world::EntityId Camera = Scene.Spawn("Camera");
    Scene.AddOrReplace<world::TransformComponent>(
        Camera,
        world::TransformComponent{.Position = core::WorldPosition64{1.0, Height, 3.0}}
    );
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

    const render::RenderScene Placed = Engine.BuildWorldRenderScene();
    REQUIRE(Engine.GetViewerCameraInfo().Placed);
    CHECK(Engine.GetViewerCameraInfo().Position.Y == Catch::Approx(2.0));
    CHECK(Placed.Camera.WorldOrigin.Y == Catch::Approx(2.0));
    CHECK(Engine.Inspect()["viewer_camera"]["placed"].AsBool() == true);

    FlyUp(Engine);
    const f64 FlownHeight = Engine.GetViewerCameraInfo().Position.Y;
    CHECK(FlownHeight > 2.0 + 1e-4);
    CHECK(SceneCameraHeight(Engine) == Catch::Approx(2.0));
    const render::RenderScene Flown = Engine.BuildWorldRenderScene();
    CHECK(Flown.Camera.WorldOrigin.Y == Catch::Approx(FlownHeight));
    CHECK(Flown.CameraCutKey == Placed.CameraCutKey);

    Engine.SetViewerCameraEnabled(false);
    const render::RenderScene Game = Engine.BuildWorldRenderScene();
    CHECK(Game.Camera.WorldOrigin.Y == Catch::Approx(2.0));
    CHECK(Game.CameraCutKey != Placed.CameraCutKey);
    FlyUp(Engine);
    CHECK(SceneCameraHeight(Engine) > 2.0 + 1e-4);
    CHECK(Engine.GetViewerCameraInfo().Position.Y == Catch::Approx(FlownHeight));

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

TEST_CASE(
    "FocusViewerCamera keeps the view direction and backs off until the sphere fits the camera's view",
    "[runtime][camera]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_viewer_focus");
    std::filesystem::create_directories(Content.Path / "scenes");

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-viewer-focus");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    WriteCameraScene(Engine.GetVfs(), "engine://scenes/camera.scene.json", 2.0);
    REQUIRE(Engine.LoadScene("engine://scenes/camera.scene.json"));
    Engine.SetViewerCameraEnabled(true);
    REQUIRE(Engine.StepFrame());
    const world::EntityId Camera = world::ActiveCameraOf(std::as_const(Engine.GetWorld()));
    REQUIRE(Engine.GetWorld().IsAlive(Camera));
    Engine.GetWorld().AddOrReplace<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    const render::RenderScene Before = Engine.BuildWorldRenderScene();

    const core::WorldPosition64 Center{10.0, 1.0, -5.0};
    constexpr f32 RadiusM = 2.0f;
    Engine.FocusViewerCamera(Center, RadiusM);

    const runtime::ViewerCameraInfo Focused = Engine.GetViewerCameraInfo();
    const f64 ExpectedDistanceM = RadiusM / std::sin(0.5 * glm::radians(90.0));
    CHECK(Focused.Position.DistanceTo(Center) == Catch::Approx(ExpectedDistanceM).epsilon(1e-4));
    const core::Vec3 Forward = Focused.Rotation * core::Axis::Forward;
    const core::Vec3 ToCenter = glm::normalize(core::Vec3{Center.OffsetFrom(Focused.Position)});
    CHECK(glm::dot(Forward, ToCenter) == Catch::Approx(1.0f).epsilon(1e-4));
    const render::RenderScene After = Engine.BuildWorldRenderScene();
    CHECK(After.Camera.WorldOrigin.DistanceTo(Focused.Position) == Catch::Approx(0.0).margin(1e-6));
    CHECK(After.CameraCutKey != Before.CameraCutKey);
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

TEST_CASE("Scene cameras emit a non-shadowing Camera preview mesh while editing", "[runtime][camera][render]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_camera_preview_mesh");
    std::filesystem::create_directories(Content.Path / "scenes");

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-preview-mesh");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    WriteCameraScene(Engine.GetVfs(), "engine://scenes/camera.scene.json", 2.0);
    REQUIRE(Engine.LoadScene("engine://scenes/camera.scene.json"));
    Engine.SetSimulationPaused(true);
    Engine.SetViewerCameraEnabled(true);
    REQUIRE(Engine.StepFrame());

    const auto CountCameraPreviews = [](const render::RenderScene& Scene) {
        usize Count = 0u;
        for (const render::RenderObject& Object : Scene.Objects) {
            if (Object.CookedMeshPath.starts_with("engine://models/editor_camera")) {
                ++Count;
            }
        }
        return Count;
    };

    // Off by default so headless captures and gameplay stay unchanged.
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);

    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"cameras", true}}));
    const render::RenderScene Editing = Engine.BuildWorldRenderScene();
    REQUIRE(CountCameraPreviews(Editing) == 1u);
    const world::EntityId Camera = world::ActiveCameraOf(std::as_const(Engine.GetWorld()));
    const render::RenderObject& Preview = Editing.Objects.front();
    CHECK(Preview.EntityId == Camera.Pack64());
    CHECK_FALSE(Preview.CastShadows);
    CHECK_FALSE(Preview.UseBindlessChecker);
    CHECK(Preview.WorldPosition.Y == Catch::Approx(2.0));

    // Hide camera previews during live play when viewing through the game camera.
    Engine.SetViewerCameraEnabled(false);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrame());
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);

    // Entities that already own a MeshComponent keep their own mesh instead of adding a preview.
    Engine.SetViewerCameraEnabled(true);
    Engine.GetWorld().AddOrReplace<world::MeshComponent>(Camera).MeshAssetPath =
        core::MeshPath("engine://primitives/box");
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);
    Engine.Shutdown();
}
