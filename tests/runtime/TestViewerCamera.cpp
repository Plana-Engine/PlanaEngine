#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <string_view>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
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

constexpr f32 PreviewMeshRadiusM = 0.35f;

asset::MeshLease RegisterCameraPreviewMesh(runtime::Runtime& Engine) {
    asset::MeshAssetData Mesh;
    Mesh.Header.BoundingSphere = {0.0f, 0.0f, 0.0f, PreviewMeshRadiusM};
    return Engine.GetAssetManager().RegisterMemoryMesh(
        "engine://editor/models/editor_camera/editor_camera.gltf/mesh_0",
        std::move(Mesh)
    );
}

usize CountCameraPreviews(const render::RenderScene& Scene) {
    return static_cast<usize>(std::ranges::count_if(Scene.Objects, [](const render::RenderObject& Object) {
        return Object.CookedMeshPath.GetText().starts_with("engine://editor/models/editor_camera/editor_camera.gltf");
    }));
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
    world::ProjectionComponent& GameLens = Engine.GetWorld().AddOrReplace<world::ProjectionComponent>(Camera);
    GameLens.FovYDeg = core::Degrees{20.0f};
    GameLens.FarPlaneM = 5.0f;
    const render::RenderScene Before = Engine.BuildWorldRenderScene();

    const core::WorldPosition64 Center{10.0, 1.0, -5.0};
    constexpr f32 RadiusM = 2.0f;
    Engine.FocusViewerCamera(Center, RadiusM);

    const runtime::ViewerCameraInfo Focused = Engine.GetViewerCameraInfo();
    const f64 ExpectedDistanceM = RadiusM / std::sin(0.5 * glm::radians(55.0));  // the viewer's own lens
    CHECK(Focused.Position.DistanceTo(Center) == Catch::Approx(ExpectedDistanceM).epsilon(1e-4));
    const core::Vec3 Forward = Focused.Rotation * core::Axis::Forward;
    const core::Vec3 ToCenter = glm::normalize(core::Vec3{Center.OffsetFrom(Focused.Position)});
    CHECK(glm::dot(Forward, ToCenter) == Catch::Approx(1.0f).epsilon(1e-4));
    const render::RenderScene After = Engine.BuildWorldRenderScene();
    CHECK(After.Camera.WorldOrigin.DistanceTo(Focused.Position) == Catch::Approx(0.0).margin(1e-6));
    CHECK(After.CameraCutKey != Before.CameraCutKey);
    CHECK(After.Camera.FarPlane > 1000.0f);

    // From above a thing, a view that looks up does not back off through the floor.
    Engine.PlaceViewerCamera(
        Center.Translated(core::Vec3{0.0f, 3.0f, 8.0f}),
        core::QuatFromPitchYawRollDeg({10.0f, 0.0f, 0.0f})
    );
    Engine.FocusViewerCamera(Center, RadiusM);
    CHECK(Engine.GetViewerCameraInfo().Position.Y > Center.Y);
    Engine.Shutdown();
}

TEST_CASE("The mouse zooms, pans, orbits and changes the speed of the viewer camera", "[runtime][camera]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-viewer-mouse")));
    const auto Place = [&Engine] {
        Engine.PlaceViewerCamera(core::WorldPosition64{0.0, 2.0, 5.0}, core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    };
    const auto Position = [&Engine] {
        return Engine.GetViewerCameraInfo().Position;
    };
    Engine.SetFreeCameraEnabled(true);
    Engine.SetViewerCameraEnabled(true);

    Place();
    Engine.ZoomViewerCamera(2.0f);
    const f64 ZoomedM = 5.0 - Position().Z;
    CHECK(ZoomedM > 0.5);
    Engine.ZoomViewerCamera(-2.0f);
    CHECK(Position().Z == Catch::Approx(5.0));

    // The camera follows the mouse: right, and up for a mouse moving up.
    Engine.PanViewerCamera(core::Vec2{100.0f, -50.0f});
    const f64 PannedM = Position().X;
    CHECK(PannedM > 0.1);
    CHECK(Position().Y == Catch::Approx(2.0 + (0.5 * PannedM)));
    CHECK(Position().Z == Catch::Approx(5.0));

    Place();
    FlyUp(Engine);
    const f64 FlownM = Position().Y - 2.0;
    Engine.ScaleViewerCameraSpeed(2.0f);
    Place();
    FlyUp(Engine);
    CHECK(Position().Y - 2.0 == Catch::Approx(FlownM * 1.44).epsilon(1e-3));
    Engine.ScaleViewerCameraSpeed(-1000.0f);
    Place();
    FlyUp(Engine);
    CHECK(Position().Y - 2.0 == Catch::Approx(FlownM * 0.1).epsilon(1e-3));

    // A pivot off the middle of the view stays where it is drawn.
    Place();
    const core::WorldPosition64 Pivot{1.0, 1.0, 0.0};
    const auto SeenPivot = [&] {
        const runtime::ViewerCameraInfo View = Engine.GetViewerCameraInfo();
        return core::Vec3{glm::inverse(glm::dquat{View.Rotation}) * Pivot.OffsetFrom(View.Position)};
    };
    const core::Vec3 Before = SeenPivot();
    Engine.OrbitViewerCamera(Pivot, core::Vec2{300.0f, 120.0f});
    CHECK(glm::length(SeenPivot() - Before) < 1e-4f);
    // Dragging right and down shows the pivot's left side and top.
    CHECK(Position().X < 0.0);
    CHECK(Position().Y > 2.0);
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

    const asset::MeshLease PreviewMesh = RegisterCameraPreviewMesh(Engine);

    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);

    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"cameras", true}}));
    Engine.FocusViewerCamera(core::WorldPosition64{1.0, 2.0, 3.0}, 2.0f);
    const render::RenderScene Editing = Engine.BuildWorldRenderScene();
    REQUIRE(CountCameraPreviews(Editing) == 1u);
    const world::EntityId Camera = world::ActiveCameraOf(std::as_const(Engine.GetWorld()));
    const render::RenderObject& Preview = Editing.Objects.front();
    CHECK(Preview.EntityId == Camera.Pack64());
    CHECK_FALSE(Preview.CastShadows);
    CHECK_FALSE(Preview.UseBindlessChecker);
    CHECK(Preview.WorldPosition.Y == Catch::Approx(2.0));

    Engine.SetViewerCameraEnabled(false);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrame());
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);

    Engine.SetViewerCameraEnabled(true);
    Engine.GetWorld().AddOrReplace<world::MeshComponent>(Camera).MeshAssetPath =
        core::MeshPath("engine://primitives/box");
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);
    Engine.Shutdown();
}

TEST_CASE(
    "A Camera preview mesh hides while the view is inside it or too close to fit it",
    "[runtime][camera][render]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_camera_preview_overlap");
    std::filesystem::create_directories(Content.Path / "scenes");

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-camera-preview-overlap");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    WriteCameraScene(Engine.GetVfs(), "engine://scenes/camera.scene.json", 2.0);
    REQUIRE(Engine.LoadScene("engine://scenes/camera.scene.json"));
    const asset::MeshLease PreviewMesh = RegisterCameraPreviewMesh(Engine);
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"cameras", true}}));
    REQUIRE(Engine.StepFrame());

    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);

    // The viewer camera starts at the game camera's pose, so inside its mesh.
    Engine.SetViewerCameraEnabled(true);
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 0u);

    const world::EntityId Other = Engine.GetWorld().Spawn("Other Camera");
    Engine.GetWorld().AddOrReplace<world::TransformComponent>(
        Other,
        world::TransformComponent{.Position = core::WorldPosition64{1.0, 2.0, -7.0}}
    );
    Engine.GetWorld().AddOrReplace<world::CameraComponent>(Other).IsActive = false;
    REQUIRE(Engine.StepFrame());
    const render::RenderScene Opened = Engine.BuildWorldRenderScene();
    REQUIRE(CountCameraPreviews(Opened) == 1u);
    CHECK(Opened.Objects.front().EntityId == Other.Pack64());

    // Out of the mesh but too close to see all of it, then at the distance that frames it.
    const core::WorldPosition64 CameraPosition{1.0, 2.0, 3.0};
    Engine.FocusViewerCamera(CameraPosition, 0.8f * PreviewMeshRadiusM);
    CHECK(Engine.GetViewerCameraInfo().Position.DistanceTo(CameraPosition) > PreviewMeshRadiusM);
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 1u);
    Engine.FocusViewerCamera(CameraPosition, PreviewMeshRadiusM);
    CHECK(CountCameraPreviews(Engine.BuildWorldRenderScene()) == 2u);
    Engine.Shutdown();
}

TEST_CASE("The viewer camera looks along an axis without perspective until it is turned", "[runtime][camera]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-viewer-axis")));
    Engine.SetViewerCameraEnabled(true);
    const core::WorldPosition64 Pivot{1.0, 0.0, -2.0};
    Engine.PlaceViewerCamera(core::WorldPosition64{1.0, 0.0, 8.0}, core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    Engine.ViewAlong(-core::Axis::Up, Pivot);
    const auto Seen = [&Engine] {
        return Engine.BuildWorldRenderScene().Camera;
    };
    CHECK(Seen().Orthographic);
    CHECK(glm::dot(Seen().Forward, -core::Axis::Up) == Catch::Approx(1.0f));
    CHECK(glm::dot(Seen().Up, core::Axis::Forward) == Catch::Approx(1.0f));
    const f32 HeightM = Seen().OrthographicHeight;
    CHECK(HeightM == Catch::Approx(20.0f * std::tan(glm::radians(27.5f))));
    Engine.ZoomViewerCamera(1.0f);
    CHECK(Seen().OrthographicHeight < HeightM);
    Engine.ZoomViewerCamera(-1.0f);
    CHECK(Seen().OrthographicHeight == Catch::Approx(HeightM));

    Engine.OrbitViewerCamera(Pivot, core::Vec2{0.0f, 0.0f});
    CHECK(Seen().Orthographic);
    Engine.ViewInPerspective();
    CHECK_FALSE(Seen().Orthographic);
    CHECK(Engine.GetViewerCameraInfo().Position.DistanceTo(Pivot) == Catch::Approx(10.0).epsilon(1e-4));
    Engine.Shutdown();
}
