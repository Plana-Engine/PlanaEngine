// Making, naming, hiding, copying and deleting entities the way a person does it, and what the status bar says to it.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <initializer_list>
#include <string>
#include <string_view>

#include "TestGpu.h"
#include "TestKeys.h"
#include "TestValueOf.h"
#include "ViewportView.h"
#include "YardShell.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Approx;
using platform::KeyCode;
using test::YardShell;

namespace {

constexpr const char* GroupUuid = "018f3a10-0000-4000-8000-0000000000b1";
constexpr const char* ChildUuid = "018f3a10-0000-4000-8000-0000000000b2";
constexpr const char* LampUuid = "018f3a10-0000-4000-8000-0000000000b3";
constexpr const char* CrateUuid = "018f3a10-0000-4000-8000-0000000000b4";

[[nodiscard]] core::Json MakeEntity(std::string_view Uuid, std::string_view Name, const core::Json& Components) {
    core::Json All = Components;
    if (!All.Contains("Transform")) {
        All["Transform"] = core::Json::MakeObject();
    }
    return {{"uuid", Uuid}, {"name", Name}, {"components", All}};
}

// The Outliner lists them in this order: group, child under it, lamp, crate.
[[nodiscard]] core::Json MakeRoom() {
    return {
        {"schema_version", 5},
        {"scene_name", "yard"},
        {"entities",
         {MakeEntity(GroupUuid, "group", core::Json::MakeObject()),
          MakeEntity(ChildUuid, "child", {{"ChildOf", {{"parent", GroupUuid}}}}),
          MakeEntity(LampUuid, "lamp", {{"PointLight", core::Json::MakeObject()}}),
          MakeEntity(CrateUuid, "crate", {{"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}}})}},
    };
}

// Opens the group's row, so every row is there, and leaves nothing selected.
void OpenGroupRow(YardShell& Test) {
    Test.Click(Test.OutlinerRow(0));
    Test.Press(KeyCode::Right);
    Test.Session.SelectEntity({});
    Test.Step(1);
}

// Finds a command by its name in the command search and runs it.
void RunByName(YardShell& Test, std::string_view Name) {
    Test.Press(KeyCode::KeyP, {KeyCode::LeftControl});
    Test.Type(Name);
    Test.Submit();
}

[[nodiscard]] bool Says(const YardShell& Test, std::string_view Text) {
    INFO(Test.Session.GetStatusText());
    return Test.Session.GetStatusText().contains(Text);
}

[[nodiscard]] std::string NameOf(const YardShell& Test, world::EntityId Entity) {
    return Test.Yard.GetWorld().Get<world::NameComponent>(Entity).Name;
}

[[nodiscard]] world::Visibility VisibilityOf(const YardShell& Test, std::string_view Uuid) {
    const auto* const Set = Test.Yard.GetWorld().TryGet<world::VisibilityComponent>(Test.Yard.Find(Uuid));
    return Set != nullptr ? Set->Value : world::Visibility::Inherited;
}

[[nodiscard]] core::Vec2 EyeOf(const YardShell& Test, u32 Row) {
    const ui::UiNodeRect Rows = test::ValueOf(Test.Session.FindShellNode("outliner_rows"));
    return Rows.MinPixels + core::Vec2{Rows.SizePixels.x - 13.0f, (22.0f * static_cast<f32>(Row)) + 11.0f};
}

}  // namespace

TEST_CASE("plana::editor a Shift range grows and shrinks from the first picked row", "[editor][selection]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Click(Test.OutlinerRow(1));
    Test.Click(Test.OutlinerRow(3), {KeyCode::LeftShift});
    CHECK(Test.Session.GetSelectedEntities().size() == 3u);
    Test.Click(Test.OutlinerRow(2), {KeyCode::LeftShift});
    CHECK(Test.Session.GetSelectedEntities().size() == 2u);
    CHECK_FALSE(Test.IsSelected(CrateUuid));
    Test.Click(Test.OutlinerRow(0), {KeyCode::LeftShift});
    CHECK(Test.Session.GetSelectedEntities().size() == 2u);
    CHECK(Test.IsSelected(GroupUuid));
    CHECK(Test.IsSelected(ChildUuid));
    CHECK_FALSE(Test.IsSelected(LampUuid));
}

TEST_CASE("plana::editor the Outliner finds entities by component and Enter picks the first", "[editor][selection]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Click(Test.MiddleOf("outliner_search"));
    Test.Type("point light");
    Test.Submit();
    CHECK(Test.IsSelected(LampUuid));
    CHECK(Test.Session.GetSelectedEntities().size() == 1u);
}

TEST_CASE("plana::editor keys for a selected entity say what is missing without one", "[editor][shell]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Press(KeyCode::Delete);
    CHECK(Says(Test, "Select an entity first"));
    Test.Press(KeyCode::F2);
    CHECK(Says(Test, "Select an entity first"));
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());
}

TEST_CASE("plana::editor play keys that have nothing to do say so", "[editor][shell]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Press(KeyCode::F7);
    CHECK(Says(Test, "Pause a play first"));
    for (u32 Presses = 0; Presses < 16u; ++Presses) {
        Test.Press(KeyCode::Equals, {KeyCode::LeftControl});
    }
    CHECK(Says(Test, "This is the fastest play speed"));
}

TEST_CASE("plana::editor undoing a delete brings the entity back selected and names it", "[editor][undo]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Click(Test.OutlinerRow(0));
    Test.Press(KeyCode::Delete);
    CHECK_FALSE(Test.Yard.HasEntity(ChildUuid));
    // One row was deleted, whatever was under it.
    CHECK(Says(Test, "Deleted 'group'"));

    Test.Press(KeyCode::KeyZ, {KeyCode::LeftControl});
    CHECK(Test.Yard.HasEntity(ChildUuid));
    CHECK(Test.IsSelected(GroupUuid));
    CHECK(Test.Session.GetSelectedEntities().size() == 1u);
    CHECK(Says(Test, "group"));
    // In the order they had.
    Test.Click(Test.OutlinerRow(1));
    CHECK(Test.IsSelected(ChildUuid));
}

TEST_CASE("plana::editor Rename keeps to its entity and takes no blank or unchanged name", "[editor][undo]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Click(Test.OutlinerRow(2));
    Test.Press(KeyCode::F2);
    Test.Submit();
    CHECK_FALSE(Test.Yard.HasEdits());

    // What is selected while the dialog is open does not change what it renames.
    Test.Press(KeyCode::F2);
    Test.Session.SelectEntity(Test.Yard.Find(CrateUuid));
    Test.Step(1);
    Test.Type("  beacon ");
    Test.Submit();
    CHECK(NameOf(Test, Test.Yard.Find(CrateUuid)) == "crate");
    CHECK(NameOf(Test, Test.Yard.Find(LampUuid)).ends_with("beacon"));

    CHECK_FALSE(Test.Yard.Try("entity_patch", {{"uuid", LampUuid}, {"set_name", "   "}}).has_value());
}

TEST_CASE("plana::editor what Create makes has its own name and a useful place", "[editor][shell]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    const world::World& World = Test.Yard.GetWorld();
    RunByName(Test, "create: cube");
    const world::EntityId First = Test.Session.GetSelectedEntity();
    REQUIRE(World.IsAlive(First));
    CHECK(Says(Test, "Created 'Cube'"));
    RunByName(Test, "create: cube");
    const world::EntityId Second = Test.Session.GetSelectedEntity();
    REQUIRE(Second != First);
    CHECK(NameOf(Test, First) == "Cube");
    CHECK(NameOf(Test, Second) != "Cube");
    CHECK(NameOf(Test, Second).starts_with("Cube"));

    // A sun shines down, not along the ground.
    RunByName(Test, "create: directional light");
    const world::EntityId Sun = Test.Session.GetSelectedEntity();
    REQUIRE(World.Has<world::DirectionalLightComponent>(Sun));
    const core::Vec3 Shines = World.Get<world::TransformComponent>(Sun).Rotation * core::Vec3{0.0f, 0.0f, -1.0f};
    CHECK(Shines.y < -0.5f);
    RunByName(Test, "create: directional light");
    CHECK(Says(Test, "a scene has one sun"));

    // A second sky would do nothing.
    RunByName(Test, "create: environment");
    const world::EntityId Sky = Test.Session.GetSelectedEntity();
    REQUIRE(World.Has<world::EnvironmentComponent>(Sky));
    Test.Session.SelectEntity({});
    RunByName(Test, "create: environment");
    CHECK(Test.Session.GetSelectedEntity() == Sky);
}

TEST_CASE("plana::editor a second camera does not take the game's view", "[editor][shell]") {
    core::Json Room = MakeRoom();
    constexpr const char* CameraUuid = "018f3a10-0000-4000-8000-0000000000b5";
    Room["entities"].PushBack(MakeEntity(CameraUuid, "eye", {{"Camera", core::Json::MakeObject()}}));
    YardShell Test(Room);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    RunByName(Test, "create: camera");
    const world::EntityId Made = Test.Session.GetSelectedEntity();
    REQUIRE(Test.Yard.GetWorld().Has<world::CameraComponent>(Made));
    CHECK_FALSE(Test.Yard.GetWorld().Get<world::CameraComponent>(Made).IsActive);
    CHECK(Says(Test, "still looks through 'eye'"));
}

TEST_CASE("plana::editor the eye tells what hides an entity and brings its own value back", "[editor][shell]") {
    core::Json Room = MakeRoom();
    Room["entities"].PushBack(
        MakeEntity("018f3a10-0000-4000-8000-0000000000b6", "shown", {{"Visibility", {{"value", "Visible"}}}})
    );
    YardShell Test(Room);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Click(EyeOf(Test, 0));
    REQUIRE(VisibilityOf(Test, GroupUuid) == world::Visibility::Hidden);
    Test.Click(EyeOf(Test, 1));
    CHECK(VisibilityOf(Test, ChildUuid) == world::Visibility::Inherited);
    CHECK(Says(Test, "'child' stays hidden"));

    Test.Click(EyeOf(Test, 4));
    CHECK(VisibilityOf(Test, "018f3a10-0000-4000-8000-0000000000b6") == world::Visibility::Hidden);
    Test.Click(EyeOf(Test, 4));
    CHECK(VisibilityOf(Test, "018f3a10-0000-4000-8000-0000000000b6") == world::Visibility::Visible);

    // On a selected row it is for all selected ones, in one undo step.
    Test.Click(Test.OutlinerRow(2));
    Test.Click(Test.OutlinerRow(3), {KeyCode::LeftShift});
    Test.Click(EyeOf(Test, 3));
    CHECK(VisibilityOf(Test, LampUuid) == world::Visibility::Hidden);
    CHECK(VisibilityOf(Test, CrateUuid) == world::Visibility::Hidden);
    Test.Yard.Undo();
    CHECK(VisibilityOf(Test, LampUuid) == world::Visibility::Inherited);
    CHECK(VisibilityOf(Test, CrateUuid) == world::Visibility::Inherited);
}

TEST_CASE("plana::editor dragging the gizmo with Alt moves a copy", "[editor][viewport]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    const world::EntityId Crate = Test.Yard.Find(CrateUuid);
    Test.Session.SelectEntity(Crate);
    Test.Press(KeyCode::KeyF);
    Test.Step(30);

    const core::WorldPosition64 Start = Test.PlaceOf(Crate);
    const ui::UiNodeRect Image = test::ValueOf(Test.Session.FindShellNode("viewport_image"));
    const editor::ViewportView View{
        .Camera = Test.Yard.GetEngine().TryGetRenderer()->GetRenderCamera(),
        .MinPixels = Image.MinPixels,
        .SizePixels = Image.SizePixels,
    };
    const f64 GrabM = static_cast<f64>(View.MetersPerPixelAt(Start) * 65.0f);
    const core::Vec2 Grab = Test.PixelsOf(Crate, {0.0, GrabM, 0.0});
    const core::Vec2 Raised = Test.PixelsOf(Crate, {0.0, GrabM + 0.4, 0.0});
    Test.Pointer(Grab, false, false, {KeyCode::LeftAlt});
    Test.Pointer(Grab, true, true, {KeyCode::LeftAlt});
    Test.Pointer((Grab + Raised) * 0.5f, true, false, {KeyCode::LeftAlt});
    Test.Pointer(Raised, true, false, {KeyCode::LeftAlt});
    Test.Pointer(Raised, false, true, {KeyCode::LeftAlt});
    Test.Step(2);

    CHECK(Test.PlaceOf(Crate).Y == Approx(Start.Y).margin(1e-6));
    const world::EntityId Copy = Test.Session.GetSelectedEntity();
    REQUIRE(Copy != Crate);
    CHECK(Test.PlaceOf(Copy).Y > Start.Y + 0.2);
}

TEST_CASE("plana::editor a file name typed without a folder or ending is completed", "[editor][shell]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Click(Test.OutlinerRow(3));
    RunByName(Test, "make prefab...");
    REQUIRE(Test.Session.FindShellNode("dialog_box").has_value());
    test::EraseText(Test.Yard.GetEngine().GetPlatform(), "game://prefabs/crate.prefab.json");
    Test.Step(1);
    Test.Type("big_crate");
    Test.Submit();
    CHECK(Test.Yard.ReadText("game://prefabs/big_crate.prefab.json").contains("entities"));
    CHECK(Says(Test, "game://prefabs/big_crate.prefab.json"));
}

TEST_CASE("plana::editor Add Component brings what the component needs", "[editor][shell][undo]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    const world::World& World = Test.Yard.GetWorld();
    const auto Has = [&World, &Test](std::string_view Component) {
        const world::IComponentPool* const Pool = World.FindPoolByName(Component);
        return Pool != nullptr && Pool->GetRaw(Test.Yard.Find(GroupUuid)) != nullptr;
    };
    Test.Click(Test.OutlinerRow(0));
    RunByName(Test, "add component");
    Test.Type("Behavior");
    Test.Submit();
    CHECK(Has("Behavior"));
    CHECK(Has("AiController"));
    CHECK(Says(Test, "AiController"));
    Test.Yard.Undo();
    CHECK_FALSE(Has("Behavior"));
    CHECK_FALSE(Has("AiController"));
}
TEST_CASE(
    "plana::editor copied entities are pasted with everything under them, and undone in one step",
    "[editor][edit]"
) {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    const usize Before = Test.CountEntities();
    Test.Click(Test.OutlinerRow(0));
    Test.Press(KeyCode::KeyC, {KeyCode::LeftControl});
    CHECK(Says(Test, "Copied group"));
    Test.Press(KeyCode::KeyV, {KeyCode::LeftControl});
    CHECK(Test.CountEntities() == Before + 2u);
    REQUIRE(Test.Session.GetSelectedEntities().size() == 1u);
    const world::EntityId Pasted = Test.Session.GetSelectedEntities().front();
    CHECK(NameOf(Test, Pasted) == "group 2");
    CHECK_FALSE(Test.IsSelected(GroupUuid));
    Test.Press(KeyCode::KeyZ, {KeyCode::LeftControl});
    CHECK(Test.CountEntities() == Before);
    CHECK(Test.Yard.HasEntity(GroupUuid));
}

TEST_CASE("plana::editor a cut entity comes back with a paste under the same name", "[editor][edit]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    const usize Before = Test.CountEntities();
    Test.Click(Test.OutlinerRow(2));
    Test.Press(KeyCode::KeyX, {KeyCode::LeftControl});
    CHECK_FALSE(Test.Yard.HasEntity(LampUuid));
    Test.Press(KeyCode::KeyV, {KeyCode::LeftControl});
    CHECK(Test.CountEntities() == Before);
    REQUIRE(Test.Session.GetSelectedEntities().size() == 1u);
    const world::EntityId Pasted = Test.Session.GetSelectedEntities().front();
    CHECK(NameOf(Test, Pasted) == "lamp");
    CHECK(Test.Yard.GetWorld().Has<world::PointLightComponent>(Pasted));
}

TEST_CASE("plana::editor a clipboard without entities is not pasted", "[editor][edit]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    const usize Before = Test.CountEntities();
    for (const char* const Text : {"a sentence", "5", "{}", R"({"entities": 5})"}) {
        CAPTURE(Text);
        Test.Yard.GetEngine().GetPlatform().SetClipboardText(Text);
        Test.Press(KeyCode::KeyV, {KeyCode::LeftControl});
        CHECK(Says(Test, "The clipboard holds no entities"));
        CHECK(Test.CountEntities() == Before);
    }
}

TEST_CASE("plana::editor the arrow keys walk the Outliner and Ctrl+A selects all of it", "[editor][selection]") {
    YardShell Test(MakeRoom());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor editing test");
    }
    OpenGroupRow(Test);
    Test.Click(Test.OutlinerRow(0));
    Test.Press(KeyCode::Down);
    CHECK(Test.IsSelected(ChildUuid));
    CHECK(Test.Session.GetSelectedEntities().size() == 1u);
    Test.Press(KeyCode::Up);
    CHECK(Test.IsSelected(GroupUuid));
    Test.Press(KeyCode::Down, {KeyCode::LeftShift});
    CHECK(Test.Session.GetSelectedEntities().size() == 2u);
    Test.Press(KeyCode::End);
    CHECK(Test.IsSelected(CrateUuid));
    CHECK(Test.Session.GetSelectedEntities().size() == 1u);
    Test.Press(KeyCode::KeyA, {KeyCode::LeftControl});
    CHECK(Test.Session.GetSelectedEntities().size() == 4u);
    CHECK(Test.IsSelected(GroupUuid));
    CHECK(Test.IsSelected(LampUuid));
    CHECK(Test.IsSelected(CrateUuid));
}

namespace {

// A slab whose top is at half a metre, a crate three metres up and an outfit part that follows the crate.
[[nodiscard]] core::Json MakeCrateYard() {
    const core::Json Box{{"mesh_asset_path", "engine://primitives/box"}};
    return {
        {"schema_version", 5},
        {"scene_name", "yard"},
        {"entities",
         {MakeEntity(GroupUuid, "slab", {{"Transform", {{"scale", {10.0, 1.0, 10.0}}}}, {"Mesh", Box}}),
          MakeEntity(CrateUuid, "crate", {{"Transform", {{"position", {1.0, 3.0, 0.0}}}}, {"Mesh", Box}}),
          MakeEntity(
              LampUuid,
              "lamp",
              {{"Mesh", Box}, {"SkinnedMesh", core::Json::MakeObject()}, {"LeaderPose", {{"leader", CrateUuid}}}}
          )}},
    };
}

}  // namespace

TEST_CASE("plana::editor End puts the selection on the floor and H hides it", "[editor][viewport]") {
    YardShell Test(MakeCrateYard());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("Editor");
    }
    const world::World& World = Test.Yard.GetWorld();
    const world::EntityId Crate = Test.Yard.Find(CrateUuid);
    Test.Session.SelectEntity(Crate);
    Test.Step(2);

    Test.Press(KeyCode::End);
    CHECK(World.Get<world::TransformComponent>(Crate).Position.Y == Approx(1.0).margin(0.001));

    Test.Press(KeyCode::KeyH);
    CHECK_FALSE(world::IsShown(World, Crate));
    Test.Press(KeyCode::KeyH);
    CHECK(world::IsShown(World, Crate));
}

TEST_CASE("plana::editor Deleting an entity says that a field still names it", "[editor][links]") {
    YardShell Test(MakeCrateYard());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("Editor");
    }
    Test.Session.SelectEntity(Test.Yard.Find(CrateUuid));
    Test.Step(2);
    Test.Press(KeyCode::Delete);
    CHECK(Says(Test, "fields still pointing to it: 1"));
}

#endif
