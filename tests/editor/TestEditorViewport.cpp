#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <span>
#include <thread>
#include <vector>

#if defined(PLANA_BUILD_EDITOR)
#include <array>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string_view>

#include "EditorContext.h"
#include "EntityLinkPicker.h"
#include "FieldRows.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "ViewportView.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;

namespace {

struct ViewportTestEditor {
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    explicit ViewportTestEditor(runtime::GraphicsMode Graphics = runtime::GraphicsMode::Off) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-editor-viewport-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = Graphics;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        Started = Engine.Initialize(Config).has_value() &&
            Session.Initialize(Commands, editor::EditorConfig{.StartPaused = true}) && Engine.StepFrames(3) == 3;
        if (Started) {
            // The scene's cameras stand where the tests put their boxes.
            REQUIRE(Engine.GetWorld().PatchTuning(world::DebugDrawParams::TuningName, {{"cameras", false}}));
        }
    }

    ~ViewportTestEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    ViewportTestEditor(const ViewportTestEditor&) = delete;
    ViewportTestEditor& operator=(const ViewportTestEditor&) = delete;

    [[nodiscard]] core::Vec2 Middle(std::string_view NodeName) const {
        const std::optional<ui::UiNodeRect> Found = Session.FindShellNode(NodeName);
        INFO(NodeName);
        REQUIRE(Found.has_value());
        const ui::UiNodeRect Node = Found.value_or(ui::UiNodeRect{});
        return Node.MinPixels + (Node.SizePixels * 0.5f);
    }

    [[nodiscard]] editor::ViewportView View() const {
        const std::optional<ui::UiNodeRect> Image = Session.FindShellNode("viewport_image");
        REQUIRE(Image.has_value());
        const ui::UiNodeRect Node = Image.value_or(ui::UiNodeRect{});
        return {
            .Camera = Engine.TryGetRenderer()->GetRenderCamera(),
            .MinPixels = Node.MinPixels,
            .SizePixels = Node.SizePixels,
        };
    }

    [[nodiscard]] core::Vec2 PixelsOf(const core::WorldPosition64& Point) const {
        const std::optional<core::Vec2> Pixels = View().ToPixels(Point);
        REQUIRE(Pixels.has_value());
        return Pixels.value_or(core::Vec2{0.0f, 0.0f});
    }

    void Pointer(core::Vec2 At, bool Down, bool Changed, bool Ctrl = false) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = At;
        Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
        Frame.SetKeyDown(platform::KeyCode::LeftControl, Ctrl);
        if (Changed) {
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
        }
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrames(1) == 1);
    }

    void Click(core::Vec2 At, bool Ctrl = false) {
        Pointer(At, true, true, Ctrl);
        Pointer(At, false, true, Ctrl);
    }

    world::EntityId SpawnBox(std::string_view Name, f64 RightM) {
        const editor::ViewportView Seen = View();
        const core::Vec3 Right = glm::normalize(glm::cross(Seen.Camera.Forward, Seen.Camera.Up));
        world::World& World = Engine.GetWorld();
        const world::EntityId Box = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(
            Box,
            world::TransformComponent{
                .Position = Seen.Camera.WorldOrigin.Translated(core::DVec3{glm::normalize(Seen.Camera.Forward)} * 2.0)
                                .Translated(core::DVec3{Right} * RightM),
                .Scale = core::Vec3{0.2f, 0.2f, 0.2f},
            }
        );
        World.AddOrReplace<world::MeshComponent>(
            Box,
            world::MeshComponent{.MeshAssetPath = core::MeshPath("engine://primitives/box")}
        );
        return Box;
    }
};

}  // namespace

TEST_CASE("plana::editor a click on the 3D view selects the entity drawn there", "[editor][viewport]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Left = Test.SpawnBox("left", -0.4);
    const world::EntityId Right = Test.SpawnBox("right", 0.4);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    Test.Click(Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Left).Position));
    CHECK(Test.Session.GetSelectedEntity() == Left);
    Test.Click(Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Right).Position));
    CHECK(Test.Session.GetSelectedEntity() == Right);

    // The help window covers the box now.
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::F1);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    REQUIRE(Test.Session.IsHelpOpen());
    Test.Click(Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Left).Position));
    CHECK(Test.Session.GetSelectedEntity() == Right);
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::F1);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const std::optional<ui::UiNodeRect> Image = Test.Session.FindShellNode("viewport_image");
    REQUIRE(Image.has_value());
    const core::Vec2 Corner = Image.value_or(ui::UiNodeRect{}).MinPixels + core::Vec2{3.0f, 3.0f};
    Test.Click(Corner);
    CHECK(Test.Session.GetSelectedEntity() != Right);
}

TEST_CASE("plana::editor a link field picks its entity from a list or with a click", "[editor][viewport][links]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Left = Test.SpawnBox("left_box", -0.4);
    const world::EntityId Right = Test.SpawnBox("right_box", 0.4);
    const world::EntityId Camera = world::ChooseActiveCamera(World).Entity;
    World.AddOrReplace<world::DepthOfFieldComponent>(Camera, world::DepthOfFieldComponent{});
    Test.Session.SelectEntity(Camera);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto Target = [&] {
        return World.Resolve(World.Get<world::DepthOfFieldComponent>(Camera).FocusTarget);
    };
    const core::WorldPosition64 LeftAt = World.Get<world::GlobalTransformComponent>(Left).Position;

    // The search leaves the section's header and the link's row, 24 px each: its value, then the pick button.
    Test.Click(Test.Middle("details_search"));
    Test.Engine.GetPlatform().InjectTextInput("focus target");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Rows = Test.Session.FindShellNode("inspector_rows").value_or(ui::UiNodeRect{});
    const core::Vec2 Pick = Rows.MinPixels + core::Vec2{Rows.SizePixels.x - 20.0f, 24.0f + 12.0f};
    const core::Vec2 Value = Pick - core::Vec2{60.0f, 0.0f};

    Test.Click(Value);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Engine.GetPlatform().InjectTextInput("right_b");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(Test.Middle("dialog_confirm"));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());
    CHECK(Target() == Right);

    // Escape and a click beside the 3D view give the pick up, so the next click there selects as always.
    Test.Click(Pick);
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::Escape);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(Test.PixelsOf(LeftAt));
    CHECK(Test.Session.GetSelectedEntity() == Left);
    CHECK(Target() == Right);

    Test.Session.SelectEntity(Camera);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(Pick);
    Test.Click(Test.PixelsOf(LeftAt));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Target() == Left);
    CHECK(Test.Session.GetSelectedEntity() == Camera);

    Test.Click(Value);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(Test.Middle("dialog_discard"));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(World.Get<world::DepthOfFieldComponent>(Camera).FocusTarget.IsSet());
    // Each pick is one edit, undone like any other.
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Target() == Left);
}

TEST_CASE("plana::editor a picked link goes to every selected entity as one undo step", "[editor][viewport][links]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const std::array Edited = {Test.SpawnBox("left_box", -0.4), Test.SpawnBox("right_box", 0.4)};
    const world::EntityId Target = World.Spawn("the_target");
    for (const world::EntityId Entity : Edited) {
        World.AddOrReplace<world::RectLightComponent>(Entity, world::RectLightComponent{});
    }
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    for (const world::EntityId Entity : Edited) {
        Test.Click(Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Entity).Position), Entity != Edited[0]);
    }
    REQUIRE(Test.Session.GetSelectedEntities().size() == Edited.size());

    Test.Click(Test.Middle("details_search"));
    Test.Engine.GetPlatform().InjectTextInput("source mesh");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Rows = Test.Session.FindShellNode("inspector_rows").value_or(ui::UiNodeRect{});
    Test.Click(Rows.MinPixels + core::Vec2{Rows.SizePixels.x - 80.0f, 24.0f + 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Engine.GetPlatform().InjectTextInput("the_target");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(Test.Middle("dialog_confirm"));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    for (const world::EntityId Entity : Edited) {
        CHECK(World.Resolve(World.Get<world::RectLightComponent>(Entity).SourceMesh) == Target);
    }

    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    for (const world::EntityId Entity : Edited) {
        CHECK_FALSE(World.Get<world::RectLightComponent>(Entity).SourceMesh.IsSet());
    }
}

TEST_CASE("plana::editor a link's row shows the entity's name, and marks one that is gone", "[editor][links]") {
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    REQUIRE(Engine.Initialize(Config).has_value());
    world::World& World = Engine.GetWorld();
    const world::EntityId Hero = World.Spawn("Hero");
    editor::EditorContext Editor;
    Editor.RuntimePtr = &Engine;

    const auto ShowRow = [&](const world::EntityRef& Target) {
        const world::DepthOfFieldComponent Lens{.FocusTarget = Target};
        editor::FieldRows Rows;
        Rows.AddFields(editor::FieldSection{}, world::DepthOfFieldComponent::DescribeType(), &Lens);
        editor::ShowEntityLinks(Editor, Rows, 0);
        Rows.KeepMatching("FocusTarget");
        REQUIRE(Rows.Items.size() == 1u);
        return Rows.Items.front();
    };
    const world::EntityRef Link = World.MakeRef(Hero);
    CHECK(ShowRow(Link).Value == "Hero");
    CHECK(ShowRow({}).ValueStyle == "editor_muted");
    World.Despawn(Hero);
    CHECK(ShowRow(Link).ValueStyle == "editor_error");
    Engine.Shutdown();
}

TEST_CASE("plana::editor a click passes through the side of a surface that is not drawn", "[editor][viewport]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Box = Test.SpawnBox("box", 0.0);
    const core::Vec3 Forward = glm::normalize(Test.View().Camera.Forward);
    const world::EntityId Wall = World.Spawn("wall");
    World.AddOrReplace<world::MeshComponent>(
        Wall,
        world::MeshComponent{.MeshAssetPath = core::MeshPath("engine://primitives/plane")}
    );
    const auto FaceWall = [&](const core::Vec3& Front, const core::Vec3& Scale) {
        World.AddOrReplace<world::TransformComponent>(
            Wall,
            world::TransformComponent{
                .Position = Test.View().Camera.WorldOrigin.Translated(core::DVec3{Forward}),
                .Rotation = core::Quat(core::Axis::Up, Front),
                .Scale = Scale,
            }
        );
        Test.Session.SelectEntity({});
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        Test.Click(Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Box).Position));
        return Test.Session.GetSelectedEntity();
    };
    constexpr core::Vec3 Plain{1.0f, 1.0f, 1.0f};
    constexpr core::Vec3 Mirrored{-1.0f, 1.0f, 1.0f};
    CHECK(FaceWall(-Forward, Plain) == Wall);
    CHECK(FaceWall(Forward, Plain) == Box);
    CHECK(FaceWall(-Forward, Mirrored) == Box);
    CHECK(FaceWall(Forward, Mirrored) == Wall);
}

TEST_CASE("plana::editor a gizmo drag is one undo step an agent cannot cut into", "[editor][viewport][undo]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Box = Test.SpawnBox("box", 0.0);
    const world::EntityId Parent = World.Spawn("parent");
    World.AddOrReplace<world::TransformComponent>(
        Parent,
        world::TransformComponent{
            .Position = World.Get<world::TransformComponent>(Box).Position,
            .Rotation = glm::angleAxis(0.7f, glm::normalize(core::Vec3{1.0f, 2.0f, 0.5f})),
            .Scale = core::Vec3{2.0f, 2.0f, 2.0f},
        }
    );
    World.AddOrReplace<world::TransformComponent>(Box, world::TransformComponent{.Scale = core::Vec3{0.1f}});
    World.AddOrReplace<world::ChildOfComponent>(Box, world::ChildOfComponent{.Parent = World.MakeRef(Parent)});
    Test.Session.SelectEntity(Box);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const core::WorldPosition64 Start = World.Get<world::GlobalTransformComponent>(Box).Position;
    const core::Vec3 Up{0.0f, 1.0f, 0.0f};
    const f32 GrabM = Test.View().MetersPerPixelAt(Start) * 65.0f;
    const core::Vec2 Grab = Test.PixelsOf(Start.Translated(Up * GrabM));
    const core::Vec2 Raised = Test.PixelsOf(Start.Translated(Up * (GrabM + 0.32f)));
    const usize StepsBefore = Test.Commands.GetUndoStack().GetSteps().size();

    Test.Pointer(Grab, true, true);
    CHECK(Test.Session.GetSelectedEntity() == Box);
    Test.Pointer((Grab + Raised) * 0.5f, true, false);
    CHECK(World.Get<world::GlobalTransformComponent>(Box).Position.Y > Start.Y + 0.05);
    const core::Json Patch{
        {"uuid", World.GetUuid(Box).ToString()},
        {"components", {{"Transform", {{"position", {0.0, 0.0, 0.0}}}}}},
    };
    CHECK_FALSE(Test.Commands.Invoke("entity_patch", Patch, agent::EditSource::Agent("mcp")).has_value());
    Test.Pointer(Raised, true, false);
    const core::WorldPosition64 Moved = World.Get<world::GlobalTransformComponent>(Box).Position;
    CHECK(Moved.X == Approx(Start.X).margin(1e-3));
    CHECK(Moved.Y == Approx(Start.Y + 0.32).margin(5e-3));
    CHECK(Moved.Z == Approx(Start.Z).margin(1e-3));
    // Ctrl snaps while snapping is off: 0.32 m to the 0.1 m step.
    Test.Pointer(Raised, true, false, true);
    CHECK(World.Get<world::GlobalTransformComponent>(Box).Position.Y == Approx(Start.Y + 0.3).margin(1e-3));
    Test.Pointer(Raised, false, true);

    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == StepsBefore + 1u);
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.Get<world::GlobalTransformComponent>(Box).Position.Y == Approx(Start.Y).margin(1e-6));
}

TEST_CASE("plana::editor undo in the middle of a gizmo drag takes the drag back", "[editor][viewport][undo]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Box = Test.SpawnBox("box", 0.0);
    const core::Json Rename{{"uuid", World.GetUuid(Box).ToString()}, {"set_name", "crate"}};
    REQUIRE(Test.Commands.Invoke("entity_patch", Rename, agent::EditSource::Person()));
    Test.Session.SelectEntity(Box);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const core::WorldPosition64 Start = World.Get<world::TransformComponent>(Box).Position;
    const core::Vec2 Center = Test.PixelsOf(Start);
    const core::Vec2 Aside = Center + core::Vec2{40.0f, -40.0f};
    const auto PressUndo = [&] {
        platform::InputFrame Frame{};
        Frame.PointerPosition = Aside;
        Frame.SetKeyDown(platform::KeyCode::MouseLeft, true);
        Frame.SetKeyDown(platform::KeyCode::LeftControl, true);
        Frame.RecordKeyEvent(platform::KeyCode::KeyZ, true);
        Test.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    };

    bool Moves = false;
    SECTION("before it moved anything") {}
    SECTION("after it moved the box") {
        Moves = true;
    }
    Test.Pointer(Center, true, true);
    if (Moves) {
        Test.Pointer(Aside, true, false);
        REQUIRE(World.Get<world::TransformComponent>(Box).Position != Start);
    }
    PressUndo();
    Test.Pointer(Aside + core::Vec2{40.0f, 0.0f}, true, false);
    Test.Pointer(Aside + core::Vec2{40.0f, 0.0f}, false, true);
    CHECK(World.Get<world::TransformComponent>(Box).Position == Start);
    CHECK(World.Get<world::NameComponent>(Box).Name == "crate");
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == 1u);
}

TEST_CASE("plana::editor gizmo keys and toolbar buttons change what a drag does", "[editor][viewport]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Box = Test.SpawnBox("box", 0.0);
    Test.Session.SelectEntity(Box);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const world::TransformComponent Start = World.Get<world::TransformComponent>(Box);
    const core::Vec2 Center = Test.PixelsOf(Start.Position);
    const auto DragCenter = [&] {
        Test.Pointer(Center, true, true);
        Test.Pointer(Center + core::Vec2{40.0f, -40.0f}, true, false);
        Test.Pointer(Center + core::Vec2{40.0f, -40.0f}, false, true);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    };

    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyR);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    DragCenter();
    CHECK(World.Get<world::TransformComponent>(Box).Scale.x > Start.Scale.x * 1.2f);
    CHECK(World.Get<world::TransformComponent>(Box).Position == Start.Position);

    // While the right button flies the camera, W is not the move key.
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyW, {platform::KeyCode::MouseRight});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const f32 Scaled = World.Get<world::TransformComponent>(Box).Scale.x;
    DragCenter();
    CHECK(World.Get<world::TransformComponent>(Box).Scale.x > Scaled * 1.2f);

    Test.Click(Test.Middle("toolbar_move"));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    DragCenter();
    CHECK(World.Get<world::TransformComponent>(Box).Position != Start.Position);
}

TEST_CASE("plana::editor several selected entities move, copy and go together", "[editor][viewport][undo]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Left = Test.SpawnBox("left", -0.4);
    const world::EntityId Right = Test.SpawnBox("right", 0.4);
    // Moves with Right, so a drag of all three must not move it twice.
    const world::EntityId Child = World.Spawn("child");
    World.AddOrReplace<world::TransformComponent>(Child, world::TransformComponent{});
    World.AddOrReplace<world::ChildOfComponent>(Child, world::ChildOfComponent{.Parent = World.MakeRef(Right)});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto PlaceOf = [&World](world::EntityId Entity) {
        return World.Get<world::GlobalTransformComponent>(Entity).Position;
    };
    const auto Press = [&Test](platform::KeyCode Key) {
        test::PressKey(Test.Engine.GetPlatform(), Key, {platform::KeyCode::LeftControl});
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    };

    Test.Click(Test.PixelsOf(PlaceOf(Left)));
    Test.Click(Test.PixelsOf(PlaceOf(Right)), true);
    REQUIRE(Test.Session.GetSelectedEntities().size() == 2u);
    CHECK(Test.Session.GetSelectedEntity() == Right);
    const usize StepsBefore = Test.Commands.GetUndoStack().GetSteps().size();

    const core::WorldPosition64 LeftStart = PlaceOf(Left);
    const core::WorldPosition64 RightStart = PlaceOf(Right);
    const core::Vec2 Center = Test.PixelsOf(RightStart);
    Test.Pointer(Center, true, true);
    Test.Pointer(Center + core::Vec2{0.0f, -40.0f}, true, false);
    const core::Json Patch{{"uuid", World.GetUuid(Left).ToString()}, {"set_name", "mine"}};
    CHECK_FALSE(Test.Commands.Invoke("entity_patch", Patch, agent::EditSource::Agent("mcp")).has_value());
    Test.Pointer(Center + core::Vec2{0.0f, -40.0f}, false, true);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const core::DVec3 LeftMoved = PlaceOf(Left).OffsetFrom(LeftStart);
    const core::DVec3 RightMoved = PlaceOf(Right).OffsetFrom(RightStart);
    CHECK(glm::length(LeftMoved) > 0.05);
    CHECK(glm::length(LeftMoved - RightMoved) < 1e-3);
    CHECK(glm::length(PlaceOf(Child).OffsetFrom(PlaceOf(Right))) < 1e-3);
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == StepsBefore + 1u);
    Press(platform::KeyCode::KeyZ);
    CHECK(glm::length(PlaceOf(Left).OffsetFrom(LeftStart)) < 1e-3);
    CHECK(glm::length(PlaceOf(Right).OffsetFrom(RightStart)) < 1e-3);

    const usize Before = World.GetAliveEntitiesSorted().size();
    Press(platform::KeyCode::KeyD);
    CHECK(World.GetAliveEntitiesSorted().size() == Before + 3u);
    CHECK(Test.Session.GetSelectedEntities().size() == 2u);
    CHECK_FALSE(Test.Session.GetSelectedEntity() == Right);
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::Delete);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.GetAliveEntitiesSorted().size() == Before);
    CHECK(Test.Session.GetSelectedEntities().empty());
    Press(platform::KeyCode::KeyZ);
    CHECK(World.GetAliveEntitiesSorted().size() == Before + 3u);
    Press(platform::KeyCode::KeyZ);
    CHECK(World.GetAliveEntitiesSorted().size() == Before);
}

TEST_CASE("plana::editor turning several selected entities turns them around the gizmo", "[editor][viewport]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Left = Test.SpawnBox("left", -0.4);
    const world::EntityId Right = Test.SpawnBox("right", 0.0);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const world::GlobalTransformComponent LeftStart = World.Get<world::GlobalTransformComponent>(Left);
    const world::GlobalTransformComponent RightStart = World.Get<world::GlobalTransformComponent>(Right);
    Test.Click(Test.PixelsOf(LeftStart.Position));
    Test.Click(Test.PixelsOf(RightStart.Position), true);
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyE);
    REQUIRE(Test.Engine.StepFrames(1) == 1);

    const editor::ViewportView Seen = Test.View();
    core::DVec3 ToCamera = Seen.Camera.WorldOrigin.OffsetFrom(RightStart.Position);
    ToCamera.y = 0.0;
    ToCamera = glm::normalize(ToCamera);
    const core::Vec3 Side = glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, core::Vec3{ToCamera});
    // Off the point where another ring crosses it.
    const core::DVec3 OnRing = glm::normalize(ToCamera + (core::DVec3{Side} * 0.4));
    const f64 RadiusM = static_cast<f64>(Seen.MetersPerPixelAt(RightStart.Position) * 90.0f);
    const core::Vec2 Grab = Test.PixelsOf(RightStart.Position.Translated(OnRing * RadiusM));
    Test.Pointer(Grab, true, true);
    Test.Pointer(Grab + core::Vec2{30.0f, 0.0f}, true, false);
    Test.Pointer(Grab + core::Vec2{30.0f, 0.0f}, false, true);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    REQUIRE(Test.Session.GetSelectedEntities().size() == 2u);

    const auto& LeftNow = World.Get<world::GlobalTransformComponent>(Left);
    const auto& RightNow = World.Get<world::GlobalTransformComponent>(Right);
    CHECK(std::abs(glm::dot(RightNow.Rotation, RightStart.Rotation)) < 0.999f);
    CHECK(glm::length(RightNow.Position.OffsetFrom(RightStart.Position)) < 1e-3);
    const glm::dquat Turned{RightNow.Rotation * glm::inverse(RightStart.Rotation)};
    const core::DVec3 Expected = Turned * LeftStart.Position.OffsetFrom(RightStart.Position);
    CHECK(glm::length(LeftNow.Position.OffsetFrom(RightNow.Position) - Expected) < 2e-3);
}

TEST_CASE("plana::editor the mouse moves the viewer camera over the 3D view only", "[editor][viewport][camera]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    using platform::KeyCode;
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Left = Test.SpawnBox("left", -0.4);
    const world::EntityId Right = Test.SpawnBox("right", 0.4);
    Test.Session.SelectEntity(Left);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto Seen = [&Test] {
        return Test.Engine.GetViewerCameraInfo();
    };
    const auto Mouse = [&Test](core::Vec2 At, std::initializer_list<KeyCode> Held, core::Vec2 Moved, f32 Wheel) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = At;
        Frame.LookDelta = Moved;
        Frame.ScrollDelta = Wheel;
        for (const KeyCode Key : Held) {
            Frame.SetKeyDown(Key, true);
        }
        Test.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    };
    const auto Press = [&Test](core::Vec2 At, KeyCode Button, bool Alt) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = At;
        Frame.SetKeyDown(KeyCode::LeftAlt, Alt);
        Frame.SetKeyDown(Button, true);
        Frame.RecordKeyEvent(Button, true);
        Test.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    };
    const core::Vec2 None{0.0f, 0.0f};
    const core::Vec2 View = Test.Middle("viewport_image");
    const core::Vec2 Outliner = Test.Middle("outliner_rows");

    const runtime::ViewerCameraInfo Start = Seen();
    Mouse(Outliner, {}, None, 1.0f);
    Mouse(View, {KeyCode::MouseRight}, None, 1.0f);
    CHECK(Seen().Position == Start.Position);
    Mouse(View, {}, None, -1.0f);
    const core::DVec3 Back = Seen().Position.OffsetFrom(Start.Position);
    CHECK(glm::dot(Back, core::DVec3{Start.Rotation * core::Axis::Forward}) < -0.5);

    // A pan that began on the view goes on outside it, one that began outside does nothing.
    const runtime::ViewerCameraInfo Zoomed = Seen();
    Press(Outliner, KeyCode::MouseMiddle, false);
    Mouse(View, {KeyCode::MouseMiddle}, core::Vec2{50.0f, 0.0f}, 0.0f);
    CHECK(Seen().Position == Zoomed.Position);
    Mouse(View, {}, None, 0.0f);
    Press(View, KeyCode::MouseMiddle, false);
    Mouse(Outliner, {KeyCode::MouseMiddle}, core::Vec2{50.0f, 0.0f}, 0.0f);
    const core::DVec3 Panned = Seen().Position.OffsetFrom(Zoomed.Position);
    CHECK(glm::dot(Panned, core::DVec3{Start.Rotation * core::Axis::Right}) > 0.1);
    Mouse(View, {}, None, 0.0f);

    // Alt + left drag on another entity, then on the selected one's gizmo: it only orbits.
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const core::WorldPosition64 Box = World.Get<world::GlobalTransformComponent>(Left).Position;
    const f64 DistanceM = Seen().Position.DistanceTo(Box);
    for (const world::EntityId Under : {Right, Left}) {
        const core::WorldPosition64 From = Seen().Position;
        const core::Vec2 At = Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Under).Position);
        Press(At, KeyCode::MouseLeft, true);
        Mouse(At + core::Vec2{60.0f, 0.0f}, {KeyCode::MouseLeft, KeyCode::LeftAlt}, core::Vec2{60.0f, 0.0f}, 0.0f);
        Mouse(At, {}, None, 0.0f);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        CHECK(Seen().Position.DistanceTo(From) > 0.1);
        CHECK(Seen().Position.DistanceTo(Box) == Approx(DistanceM).epsilon(1e-3));
    }
    CHECK(Test.Session.GetSelectedEntity() == Left);
    CHECK(World.Get<world::GlobalTransformComponent>(Left).Position == Box);

    // Playing, the view is the game's.
    const runtime::ViewerCameraInfo Edited = Seen();
    Test.Engine.SetSimulationPaused(false);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Mouse(View, {}, None, 3.0f);
    CHECK(Seen().Position == Edited.Position);
}
#endif

TEST_CASE(
    "plana::editor the game's pointer pixels start at the 3D view's corner, not the window's",
    "[editor][viewport]"
) {
    ViewportTestEditor Test;
    REQUIRE(Test.Started);
    const std::optional<ui::UiNodeRect> Image = Test.Session.FindShellNode("viewport_image");
    REQUIRE(Image.has_value());
    const ui::UiNodeRect View = Image.value_or(ui::UiNodeRect{});
    REQUIRE(View.MinPixels.y > 0.0f);
    CHECK(glm::distance(Test.Engine.GameViewToWindow(core::Vec2{0.0f, 0.0f}), View.MinPixels) < 0.01f);
    Test.Session.Shutdown();
    CHECK(Test.Engine.GameViewToWindow(core::Vec2{0.0f, 0.0f}) == core::Vec2{0.0f, 0.0f});
}

TEST_CASE("plana::editor a drag over the 3D view selects what stands in its box", "[editor][viewport]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    Test.Engine.ClearWorldScene("empty");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const world::EntityId Left = Test.SpawnBox("left", -0.4);
    const world::EntityId Right = Test.SpawnBox("right", 0.4);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const world::World& World = Test.Engine.GetWorld();
    const core::Vec2 LeftAt = Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Left).Position);
    const core::Vec2 RightAt = Test.PixelsOf(World.Get<world::GlobalTransformComponent>(Right).Position);
    const auto DragBox = [&Test](core::Vec2 From, core::Vec2 To, bool Ctrl) {
        Test.Pointer(From, true, true, Ctrl);
        Test.Pointer(To, true, false, Ctrl);
        Test.Pointer(To, false, true, Ctrl);
    };
    const auto Selected = [&Test] {
        const std::span<const world::EntityId> All = Test.Session.GetSelectedEntities();
        return std::vector(All.begin(), All.end());
    };
    const core::Vec2 Around{60.0f, 60.0f};
    DragBox(LeftAt - Around, RightAt + Around, false);
    CHECK(Selected() == std::vector{Left, Right});
    DragBox(RightAt - Around, RightAt + Around, false);
    CHECK(Selected() == std::vector{Right});
    DragBox(LeftAt - Around, LeftAt + Around, true);
    CHECK(Selected() == std::vector{Right, Left});
}

TEST_CASE("plana::editor another click at the same place selects what is behind", "[editor][viewport]") {
    ViewportTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor viewport test");
    }
    Test.Engine.ClearWorldScene("empty");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const world::EntityId Front = Test.SpawnBox("front", 0.0);
    const world::EntityId Behind = Test.SpawnBox("behind", 0.0);
    world::World& World = Test.Engine.GetWorld();
    world::TransformComponent Farther = std::as_const(World).Get<world::TransformComponent>(Behind);
    Farther.Position = Farther.Position.Translated(core::DVec3{Test.View().Camera.Forward});
    Farther.Scale = core::Vec3{1.0f, 1.0f, 1.0f};
    World.AddOrReplace<world::TransformComponent>(Behind, Farther);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    // Beside the middle, which the gizmo of the selected box covers.
    const core::Vec2 At = Test.PixelsOf(std::as_const(World).Get<world::GlobalTransformComponent>(Front).Position) +
        core::Vec2{-15.0f, 15.0f};
    Test.Click(At);
    CHECK(Test.Session.GetSelectedEntity() == Front);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    Test.Click(At);
    CHECK(Test.Session.GetSelectedEntity() == Behind);
}
