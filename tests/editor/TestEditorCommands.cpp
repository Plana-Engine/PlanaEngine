// Editor keys and panels run the same registered commands agents call (agent::EditorCommandRegistry): the same edit by
// a person and over MCP leaves the same world, unsaved scene edits and undo steps.

#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "TestAgentTools.h"
#include "TestDetailsRows.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Uuid.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputFrame.h"
#include "plana/render_extract/PostProcessVolume.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct CommandTestEditor {
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    explicit CommandTestEditor(const std::filesystem::path& GameRoot = {}) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-editor-commands-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        Config.GameContentRootDirectory = GameRoot.string();
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        Started = Engine.Initialize(Config).has_value();
    }

    ~CommandTestEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    CommandTestEditor(const CommandTestEditor&) = delete;
    CommandTestEditor& operator=(const CommandTestEditor&) = delete;

    [[nodiscard]] ui::UiNodeRect Node(std::string_view Name) const {
        const std::optional<ui::UiNodeRect> Found = Session.FindShellNode(Name);
        INFO(Name);
        REQUIRE(Found.has_value());
        return Found.value_or(ui::UiNodeRect{});
    }

    void Pointer(core::Vec2 At, bool Down, bool Changed) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = At;
        Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
        if (Changed) {
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
        }
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrames(1) == 1);
    }

    void Click(core::Vec2 At) {
        Pointer(At, true, true);
        Pointer(At, false, true);
    }

    void Press(platform::KeyCode Key, std::initializer_list<platform::KeyCode> Held = {}) {
        test::PressKey(Engine.GetPlatform(), Key, Held);
        REQUIRE(Engine.StepFrames(1) == 1);
    }

    world::EntityId SpawnCamera(std::string_view Name) {
        world::World& World = Engine.GetWorld();
        const world::EntityId Camera = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<world::ExposureComponent>(Camera);
        return Camera;
    }

    // Drags the splitter above the Details panel up so its list is tall enough to show the Exposure row at this
    // window size.
    void MakeDetailsTaller() {
        const ui::UiNodeRect Splitter = Node("split_outliner");
        const core::Vec2 Grip = Splitter.MinPixels + (Splitter.SizePixels * 0.5f);
        Pointer(Grip, true, true);
        Pointer(Grip - core::Vec2{0.0f, 80.0f}, true, false);
        Pointer(Grip - core::Vec2{0.0f, 80.0f}, false, true);
        REQUIRE(Engine.StepFrames(1) == 1);
    }

    // A point on the slider of the selected entity's Exposure.ev100 in the Inspector: it lies between the label (40% of
    // the row) and the number field at the row's right end.
    [[nodiscard]] core::Vec2 OnExposureSlider(world::EntityId Entity, f32 Part) {
        const u32 Row =
            1u + test::FindDetailsHeaderRow(Engine.GetWorld(), Entity, world::ExposureComponent::DescribeType().Name);
        const ui::UiNodeRect List = Node("inspector_rows");
        return List.MinPixels + core::Vec2{List.SizePixels.x * Part, (24.0f * static_cast<f32>(Row)) + 12.0f};
    }

    // What an edit changes: every entity's saved fields by uuid, the unsaved scene edits and the undo steps.
    [[nodiscard]] core::Json CaptureEdits() {
        const world::World& World = Engine.GetWorld();
        core::Json Entities = core::Json::MakeObject();
        for (const world::EntityId Entity : World.GetAliveEntitiesSorted()) {
            Entities[World.GetUuid(Entity).ToString()] = World.SerializeEntity(Entity, core::FieldFilter::Saved);
        }
        core::Json Steps = core::Json::MakeArray();
        for (const agent::UndoStep& Step : Commands.GetUndoStack().GetSteps()) {
            const agent::UndoSummary Summary = Step.Summarize(Engine);
            Steps.PushBack(core::Json{{"entities", Summary.EntityCount}, {"tunings", Summary.TuningDomainCount}});
        }
        return {
            {"entities", std::move(Entities)},
            {"scene_edits", Engine.GetSceneEdits().ToJson()},
            {"undo_steps", std::move(Steps)},
        };
    }
};

}  // namespace

TEST_CASE("plana::editor and MCP make the same edit the same way", "[editor][shell][undo][mcp]") {
    CommandTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = Test.SpawnCamera("probe");
    const core::Uuid ProbeId = World.GetUuid(Probe);
    const core::Uuid DoomedId = World.GetUuid(Test.SpawnCamera("doomed"));
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.MakeDetailsTaller();
    const core::Json Start = Test.CaptureEdits();

    // The person: an Inspector slider and the Delete key.
    Test.Click(Test.OnExposureSlider(Probe, 0.5f));
    const f32 Ev100 = World.Get<world::ExposureComponent>(Probe).Ev100;
    Test.Session.SelectEntity(World.FindEntityByUuid(DoomedId));
    Test.Press(platform::KeyCode::Delete);
    CHECK_FALSE(World.FindEntityByUuid(DoomedId).IsValid());
    const core::Json ByPerson = Test.CaptureEdits();
    CHECK(ByPerson["entities"] != Start["entities"]);
    CHECK(ByPerson["undo_steps"].Size() == 2u);

    Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    CHECK(World.FindEntityByUuid(DoomedId).IsValid());
    REQUIRE(Test.Engine.StepFrames(1) == 1);  // the key is let go
    Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    CHECK(Test.CaptureEdits() == Start);

    // The same two edits as an MCP client sends them.
    agent::AgentDispatcher Mcp(Test.Commands, "mcp");
    const auto Call = [&Mcp](std::string_view Name, const core::Json& Params) {
        core::Json Result;
        i32 ErrorCode = 0;
        std::string Error;
        INFO(Name);
        CHECK(test::InvokeTool(Mcp, Name, Params, Result, ErrorCode, Error));
    };
    Call("entity_patch", {{"uuid", ProbeId.ToString()}, {"components", {{"Exposure", {{"ev100", Ev100}}}}}});
    Call("entity_despawn", {{"uuid", DoomedId.ToString()}});
    CHECK(Test.CaptureEdits() == ByPerson);

    // Mixed edits come back one by one, newest first, whoever made them.
    Test.Session.SelectEntity(Probe);
    Test.Press(platform::KeyCode::Delete);
    CHECK_FALSE(World.FindEntityByUuid(ProbeId).IsValid());
    for (u32 Undone = 0; Undone < 3u; ++Undone) {
        Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
        CHECK(World.FindEntityByUuid(ProbeId).IsValid());
        CHECK(World.FindEntityByUuid(DoomedId).IsValid() == (Undone > 0u));
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    }
    CHECK(Test.CaptureEdits() == Start);
}

TEST_CASE("plana::editor keys duplicate, step and change the speed through commands", "[editor][shell]") {
    CommandTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = Test.SpawnCamera("probe");
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const u32 AliveBefore = static_cast<u32>(World.GetAliveEntitiesSorted().size());
    Test.Press(platform::KeyCode::KeyD, {platform::KeyCode::LeftControl});
    const world::EntityId Copy = Test.Session.GetSelectedEntity();
    CHECK(World.GetAliveEntitiesSorted().size() == AliveBefore + 1u);
    CHECK(Copy != Probe);
    REQUIRE(World.IsAlive(Copy));
    CHECK(World.Get<world::NameComponent>(Copy).Name == "probe");

    // F2 opens the rename dialog with the name in its field, ready to type.
    Test.Press(platform::KeyCode::F2);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Engine.GetPlatform().InjectTextInput("_b");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Rename = Test.Node("dialog_confirm");
    Test.Click(Rename.MinPixels + (Rename.SizePixels * 0.5f));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.Get<world::NameComponent>(Copy).Name == "probe_b");
    Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    Test.Press(platform::KeyCode::F2);
    Test.Press(platform::KeyCode::Enter);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == 2u);

    u32 AdvancedFrames = 0;  // frames whose tick moved time on: a paused simulation's ticks do not
    Test.Engine.RegisterFrameHook(runtime::FrameHookPoint::BeforeRender, [&](const runtime::FrameContext&) {
        AdvancedFrames += std::as_const(World).TryGetResource<world::FixedTime>()->IsPaused() ? 0u : 1u;
    });
    Test.Press(platform::KeyCode::F9);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(AdvancedFrames == 1u);
    CHECK(Test.Engine.IsSimulationPaused());
    Test.Press(platform::KeyCode::Equals, {platform::KeyCode::LeftControl});
    CHECK(Test.Engine.GetPlaySpeed() == 1.5);
    Test.Press(platform::KeyCode::F8);
    CHECK_FALSE(Test.Engine.IsSimulationPaused());
}

TEST_CASE(
    "plana::editor components are added and removed in Details, and undo takes it back",
    "[editor][shell][undo]"
) {
    CommandTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = World.Spawn("probe");
    World.AddOrReplace<world::TransformComponent>(Probe);
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const ui::UiNodeRect Add = Test.Node("add_component");
    Test.Click(Add.MinPixels + (Add.SizePixels * 0.5f));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Session.FindShellNode("dialog_choices").has_value());
    Test.Engine.GetPlatform().InjectTextInput("pointlight");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Choices = Test.Node("dialog_choices");
    Test.Click(Choices.MinPixels + core::Vec2{40.0f, 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(World.TryGet<world::PointLightComponent>(Probe) != nullptr);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());

    // The header's button is at its right end.
    const u32 Row = test::FindDetailsHeaderRow(World, Probe, world::PointLightComponent::DescribeType().Name);
    const ui::UiNodeRect Rows = Test.Node("inspector_rows");
    const f32 HeaderY = (24.0f * static_cast<f32>(Row)) + 12.0f;
    Test.Click(Rows.MinPixels + core::Vec2{Rows.SizePixels.x - 26.0f, HeaderY});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.TryGet<world::PointLightComponent>(Probe) == nullptr);
    Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    CHECK(World.TryGet<world::PointLightComponent>(Probe) != nullptr);
    Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    CHECK(World.TryGet<world::PointLightComponent>(Probe) == nullptr);
}

TEST_CASE("plana::editor an optional field is edited only while its tick is on", "[editor][shell][undo]") {
    CommandTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = World.Spawn("probe");
    World.AddOrReplace<world::TransformComponent>(Probe);
    World.AddOrReplace<render_extract::PostProcessVolumeComponent>(Probe);
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Search = Test.Node("details_search");
    Test.Click(Search.MinPixels + (Search.SizePixels * 0.5f));
    Test.Engine.GetPlatform().InjectTextInput("saturation");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto Saturation = [&] {
        return World.Get<render_extract::PostProcessVolumeComponent>(Probe).ColorGrading.Saturation;
    };

    // The component header, the ColorGrading group, then the field: its tick starts the label.
    const ui::UiNodeRect Rows = Test.Node("inspector_rows");
    const f32 RowY = (24.0f * 2.0f) + 12.0f;
    const core::Vec2 Tick = Rows.MinPixels + core::Vec2{18.0f, RowY};
    const core::Vec2 Slider = Rows.MinPixels + core::Vec2{Rows.SizePixels.x * 0.5f, RowY};
    Test.Click(Slider);
    CHECK_FALSE(Saturation().has_value());
    Test.Click(Tick);
    CHECK(Saturation() == 1.0f);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(Slider);
    CHECK(Saturation().has_value());
    CHECK(Saturation() != 1.0f);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(Tick);
    CHECK_FALSE(Saturation().has_value());
}

TEST_CASE("plana::editor the command search finds a menu row by name and runs it", "[editor][shell]") {
    CommandTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto NameOfSelected = [&Test] {
        const auto* const Name =
            std::as_const(Test.Engine.GetWorld()).TryGet<world::NameComponent>(Test.Session.GetSelectedEntity());
        return Name != nullptr ? Name->Name : std::string();
    };

    Test.Press(platform::KeyCode::KeyP, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Engine.GetPlatform().InjectTextInput("create: ");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    // Create lists the empty entity, the cube, then the sphere.
    Test.Press(platform::KeyCode::Down);
    Test.Press(platform::KeyCode::Down);
    const ui::UiNodeRect Confirm = Test.Node("dialog_confirm");
    Test.Click(Confirm.MinPixels + (Confirm.SizePixels * 0.5f));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(NameOfSelected() == "Sphere");
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());

    // A choice can open the next dialog.
    Test.Press(platform::KeyCode::KeyP, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Engine.GetPlatform().InjectTextInput("add comp");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect First = Test.Node("dialog_choices");
    Test.Click(First.MinPixels + core::Vec2{40.0f, 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Session.FindShellNode("dialog_choices").has_value());
    Test.Press(platform::KeyCode::Escape);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());
}

TEST_CASE("plana::editor Make Prefab turns the selected entity into an instance", "[editor][shell][undo]") {
    const test::ScopedTemporaryDirectory GameRoot("plana_editor_make_prefab");
    CommandTestEditor Test(GameRoot.Path);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = Test.SpawnCamera("My Probe");
    const core::Uuid ProbeId = World.GetUuid(Probe);
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const auto MakePrefab = [&Test] {
        Test.Press(platform::KeyCode::KeyP, {platform::KeyCode::LeftControl});
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        Test.Engine.GetPlatform().InjectTextInput("make prefab");
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        for (u32 Click = 0; Click < 2u; ++Click) {
            const ui::UiNodeRect Confirm = Test.Node("dialog_confirm");
            Test.Click(Confirm.MinPixels + (Confirm.SizePixels * 0.5f));
            REQUIRE(Test.Engine.StepFrames(2) == 2);
        }
    };
    MakePrefab();
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());
    const std::filesystem::path File = GameRoot.Path / "prefabs" / "my_probe.prefab.json";
    CHECK(std::filesystem::exists(File));
    CHECK(world::FindPrefabInstanceOf(World, World.FindEntityByUuid(ProbeId)).has_value());
    CHECK(Test.Session.GetSelectedEntity() == World.FindEntityByUuid(ProbeId));

    // An instance cannot become a second prefab: the dialog stays open and says why.
    MakePrefab();
    CHECK(Test.Session.FindShellNode("dialog_box").has_value());
    Test.Press(platform::KeyCode::Escape);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    CHECK_FALSE(std::filesystem::exists(File));
}

TEST_CASE("plana::editor Make Prefab Variant writes a variant of the selected instance's prefab", "[editor][shell]") {
    const test::ScopedTemporaryDirectory GameRoot("plana_editor_make_variant");
    CommandTestEditor Test(GameRoot.Path);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    // The new variant would open in a window of its own; without an Editor to start, only that fails.
    const editor::EditorConfig Config{.StartPaused = true, .EditorExecutablePath = "no_such_editor"};
    REQUIRE(Test.Session.Initialize(Test.Commands, Config));
    const world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = Test.SpawnCamera("My Probe");
    const core::Uuid ProbeId = World.GetUuid(Probe);
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const auto RunMakeVariant = [&Test] {
        Test.Press(platform::KeyCode::KeyP, {platform::KeyCode::LeftControl});
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        Test.Engine.GetPlatform().InjectTextInput("make prefab variant");
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        const ui::UiNodeRect Run = Test.Node("dialog_confirm");
        Test.Click(Run.MinPixels + (Run.SizePixels * 0.5f));
        REQUIRE(Test.Engine.StepFrames(2) == 2);
    };
    // The camera is no prefab instance yet, so there is nothing to make a variant of.
    RunMakeVariant();
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());

    const core::Json Prefab{{"uuid", ProbeId.ToString()}, {"path", "game://prefabs/my_probe.prefab.json"}};
    REQUIRE(Test.Commands.Invoke("prefab_create", Prefab, agent::EditSource::Human()).has_value());
    Test.Session.SelectEntity(World.FindEntityByUuid(ProbeId));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    RunMakeVariant();
    const ui::UiNodeRect Make = Test.Node("dialog_confirm");
    Test.Click(Make.MinPixels + (Make.SizePixels * 0.5f));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());

    const core::Json Variant =
        test::ValueOf(Test.Engine.GetVfs().ReadJson("game://prefabs/my_probe_variant.prefab.json"));
    CHECK(Variant.StringOr("base_prefab") == "game://prefabs/my_probe.prefab.json");
    CHECK(Variant["entities"].Size() == 0u);
}

namespace {

constexpr const char* YardPostUuid = "018f3a10-0000-4000-8000-0000000000e1";
constexpr const char* YardLampUuid = "018f3a10-0000-4000-8000-0000000000e2";
constexpr std::string_view YardPath = "game://scenes/yard.scene.json";

// The Editor on a saved scene of its own, with the Post moved by the person and the Lamp by an AI.
struct UnsavedYard {
    test::ScopedTemporaryDirectory GameRoot{"plana_editor_unsaved"};
    CommandTestEditor Test{GameRoot.Path};

    void Open(const editor::EditorConfig& Config = {.StartPaused = true}) {
        const auto Entity = [](const char* Uuid, const char* Name) {
            return core::Json{
                {"uuid", Uuid},
                {"name", Name},
                {"components", {{"Transform", core::Json::MakeObject()}}}
            };
        };
        const core::Json Scene{
            {"schema_version", 5},
            {"scene_name", "yard"},
            {"entities", {Entity(YardPostUuid, "Post"), Entity(YardLampUuid, "Lamp")}},
        };
        std::filesystem::create_directories(GameRoot.Path / "scenes");
        std::ofstream(GameRoot.Path / "scenes" / "yard.scene.json") << core::ToCanonicalJsonText(Scene);
        REQUIRE(Test.Session.Initialize(Test.Commands, Config));
        REQUIRE(Test.Session.LoadScene(YardPath).has_value());
        Move(YardPostUuid, agent::EditSource::Human());
        Move(YardLampUuid, agent::EditSource::Agent("chat"));
        REQUIRE(Test.Engine.StepFrames(2) == 2);
    }
    void Move(const char* Uuid, const agent::EditSource& Source) {
        const core::Json Params{{"uuid", Uuid}, {"components", {{"Transform", {{"position", {1.0, 0.0, 0.0}}}}}}};
        REQUIRE(Test.Commands.Invoke("entity_patch", Params, Source).has_value());
    }
    [[nodiscard]] std::string ReadSceneFile(std::string_view Name) const {
        return test::ValueOf(Test.Engine.GetVfs().ReadText(std::format("game://scenes/{}", Name)));
    }
    void RunMenuRow(std::string_view Search) {
        Test.Press(platform::KeyCode::KeyP, {platform::KeyCode::LeftControl});
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        Test.Engine.GetPlatform().InjectTextInput(Search);
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        ClickNode("dialog_confirm");
    }
    void TypePath(std::string_view Shown, std::string_view Path) {
        test::EraseText(Test.Engine.GetPlatform(), Shown);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        Test.Engine.GetPlatform().InjectTextInput(Path);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        ClickNode("dialog_confirm");
    }
    [[nodiscard]] f64 GetX(const char* Uuid) const {
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(Uuid));
        const world::World& World = Test.Engine.GetWorld();
        return World.Get<world::TransformComponent>(World.FindEntityByUuid(Id)).Position.X;
    }
    [[nodiscard]] bool IsUnsaved(const char* Uuid) const {
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(Uuid));
        return Test.Engine.GetSceneEdits().FindEntityEdits(Id) != nullptr;
    }
    void ClickNode(std::string_view Name) {
        const ui::UiNodeRect Rect = Test.Node(Name);
        // The click may close the Editor, so not every frame has to run.
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = Rect.MinPixels + (Rect.SizePixels * 0.5f);
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
            Test.Engine.GetPlatform().InjectInput(Frame);
            Test.Engine.StepFrames(1);
        }
        Test.Engine.StepFrames(2);
    }
    // Closes the window as the person does; false when the engine quits.
    [[nodiscard]] bool CloseWindow() {
        platform::InputFrame Close{};
        Close.QuitRequested = true;
        Test.Engine.GetPlatform().InjectInput(Close);
        return Test.Engine.StepFrames(2) == 2;
    }
};

}  // namespace

TEST_CASE("plana::editor Changes saves and discards one entity's unsaved change", "[editor][shell][undo]") {
    UnsavedYard Yard;
    if (!Yard.Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Yard.Open();
    Yard.ClickNode("tab_changes");
    // The rows come in uuid order: the Post, then the Lamp.
    Yard.ClickNode("changes_save");
    CHECK_FALSE(Yard.IsUnsaved(YardPostUuid));
    CHECK(Yard.IsUnsaved(YardLampUuid));
    Yard.ClickNode("changes_pick");
    const auto* const Name =
        std::as_const(Yard.Test.Engine.GetWorld()).TryGet<world::NameComponent>(Yard.Test.Session.GetSelectedEntity());
    REQUIRE(Name != nullptr);
    CHECK(Name->Name == "Lamp");
    Yard.ClickNode("changes_discard");
    CHECK(Yard.GetX(YardLampUuid) == 0.0);
    CHECK(Yard.Test.Engine.GetSceneEdits().IsEmpty());
    CHECK_FALSE(Yard.Test.Session.FindShellNode("changes_save").has_value());

    Yard.Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    REQUIRE(Yard.Test.Engine.StepFrames(1) == 1);
    CHECK(Yard.GetX(YardLampUuid) == 1.0);
    Yard.ClickNode("changes_discard_all");
    CHECK(Yard.Test.Engine.GetSceneEdits().IsEmpty());
    CHECK(Yard.GetX(YardPostUuid) == 1.0);
}

TEST_CASE("plana::editor asks about unsaved changes before it closes or opens another scene", "[editor][shell]") {
    UnsavedYard Yard;
    if (!Yard.Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Yard.Open();

    REQUIRE(Yard.CloseWindow());
    REQUIRE(Yard.Test.Session.FindShellNode("dialog_discard").has_value());
    Yard.ClickNode("dialog_cancel");
    CHECK_FALSE(Yard.Test.Session.FindShellNode("dialog_box").has_value());
    CHECK(Yard.Test.Engine.GetSceneEdits().GetEntityCount() == 2u);

    SECTION("Don't Save closes") {
        REQUIRE(Yard.CloseWindow());
        Yard.ClickNode("dialog_discard");
        CHECK(Yard.Test.Engine.GetPlatform().ShouldQuit());
    }
    SECTION("Save writes the scene, then closes") {
        REQUIRE(Yard.CloseWindow());
        Yard.ClickNode("dialog_confirm");
        CHECK(Yard.Test.Engine.GetSceneEdits().IsEmpty());
        CHECK(Yard.Test.Engine.GetPlatform().ShouldQuit());
    }
    SECTION("a new scene waits for the answer") {
        Yard.Test.Press(platform::KeyCode::KeyP, {platform::KeyCode::LeftControl});
        REQUIRE(Yard.Test.Engine.StepFrames(1) == 1);
        Yard.Test.Engine.GetPlatform().InjectTextInput("empty scene");
        REQUIRE(Yard.Test.Engine.StepFrames(2) == 2);
        Yard.ClickNode("dialog_confirm");
        CHECK(Yard.Test.Engine.GetLoadedScenePath() == YardPath);
        Yard.ClickNode("dialog_discard");
        CHECK(Yard.Test.Engine.GetLoadedScenePath().empty());
        CHECK(Yard.CloseWindow() == false);
    }
}

TEST_CASE("plana::editor Save writes the open scene whoever opened it", "[editor][shell]") {
    UnsavedYard Yard;
    if (!Yard.Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Yard.Open();
    Yard.Test.Press(platform::KeyCode::KeyS, {platform::KeyCode::LeftControl});
    const std::string YardFile = Yard.ReadSceneFile("yard.scene.json");
    std::filesystem::copy_file(
        Yard.GameRoot.Path / "scenes" / "yard.scene.json",
        Yard.GameRoot.Path / "scenes" / "park.scene.json"
    );
    const agent::EditSource Agent = agent::EditSource::Agent("chat");
    REQUIRE(Yard.Test.Commands.Invoke("scene_load", {{"path", "game://scenes/park.scene.json"}}, Agent).has_value());
    REQUIRE(Yard.Test.Commands.Invoke("entity_despawn", {{"uuid", YardLampUuid}}, Agent).has_value());
    REQUIRE(Yard.Test.Engine.StepFrames(1) == 1);

    Yard.Test.Press(platform::KeyCode::KeyS, {platform::KeyCode::LeftControl});
    CHECK(Yard.ReadSceneFile("yard.scene.json") == YardFile);
    CHECK_FALSE(Yard.ReadSceneFile("park.scene.json").contains(YardLampUuid));
}

TEST_CASE("plana::editor Save As goes on in the new file", "[editor][shell]") {
    UnsavedYard Yard;
    if (!Yard.Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Yard.Open();
    const std::string YardFile = Yard.ReadSceneFile("yard.scene.json");
    const world::World& World = Yard.Test.Engine.GetWorld();
    const core::Uuid Lamp = test::ValueOf(core::Uuid::Parse(YardLampUuid));
    Yard.Test.Session.SelectEntity(World.FindEntityByUuid(Lamp));
    Yard.Test.Press(platform::KeyCode::KeyF);
    REQUIRE(Yard.Test.Engine.StepFrames(1) == 1);
    const runtime::ViewerCameraInfo View = Yard.Test.Engine.GetViewerCameraInfo();
    REQUIRE(View.Placed);

    Yard.RunMenuRow("save scene as");
    Yard.TypePath(YardPath, "nowhere://yard.scene.json");
    CHECK(Yard.Test.Session.FindShellNode("dialog_field").has_value());
    CHECK(Yard.Test.Engine.GetLoadedScenePath() == YardPath);
    CHECK(Yard.IsUnsaved(YardLampUuid));

    constexpr std::string_view ParkPath = "game://scenes/park.scene.json";
    Yard.ClickNode("dialog_field");
    Yard.TypePath("nowhere://yard.scene.json", ParkPath);
    CHECK_FALSE(Yard.Test.Session.FindShellNode("dialog_box").has_value());
    CHECK(Yard.Test.Engine.GetLoadedScenePath() == ParkPath);
    CHECK(Yard.Test.Engine.GetSceneEdits().IsEmpty());
    CHECK(Yard.GetX(YardLampUuid) == 1.0);
    CHECK(Yard.ReadSceneFile("yard.scene.json") == YardFile);
    CHECK(Yard.Test.Session.GetSelectedEntity() == World.FindEntityByUuid(Lamp));
    const runtime::ViewerCameraInfo Kept = Yard.Test.Engine.GetViewerCameraInfo();
    CHECK(Kept.Placed);
    CHECK(Kept.Position == View.Position);
    CHECK_FALSE(Yard.CloseWindow());
}

TEST_CASE("plana::editor closing with an unsaved new scene asks for its file", "[editor][shell]") {
    UnsavedYard Yard;
    if (!Yard.Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Yard.Open();
    Yard.Test.Press(platform::KeyCode::KeyS, {platform::KeyCode::LeftControl});
    Yard.RunMenuRow("empty scene");
    REQUIRE(Yard.Test.Engine.GetLoadedScenePath().empty());
    REQUIRE(Yard.Test.Commands.Invoke("entity_spawn", {{"name", "Bench"}}, agent::EditSource::Human()).has_value());
    REQUIRE(Yard.CloseWindow());
    Yard.ClickNode("dialog_confirm");
    REQUIRE(Yard.Test.Session.FindShellNode("dialog_field").has_value());

    SECTION("Save writes it and closes") {
        Yard.ClickNode("dialog_confirm");
        CHECK(Yard.ReadSceneFile("untitled.scene.json").contains("Bench"));
        CHECK(Yard.Test.Engine.GetPlatform().ShouldQuit());
    }
    SECTION("Cancel stays open, also after a later save") {
        Yard.ClickNode("dialog_cancel");
        Yard.Test.Press(platform::KeyCode::KeyS, {platform::KeyCode::LeftControl});
        REQUIRE(Yard.Test.Engine.StepFrames(1) == 1);
        Yard.ClickNode("dialog_confirm");
        CHECK(Yard.Test.Engine.GetLoadedScenePath() == "game://scenes/untitled.scene.json");
        CHECK_FALSE(Yard.Test.Engine.GetPlatform().ShouldQuit());
    }
}

TEST_CASE("plana::editor asks to restore the edits a crash left unsaved", "[editor][shell][unsaved_edits]") {
    const test::ScopedTemporaryDirectory ChatRoot("plana_editor_recover");
    const std::filesystem::path KeptFile = ChatRoot.Path / "ai_chat" / "unsaved_edits_engine.json";
    const editor::EditorConfig Config{
        .StartPaused = true,
        .AiChatStateDirectory = platform::PathToUtf8(ChatRoot.Path / "ai_chat"),
        .KeepUnsavedEdits = true,
    };
    UnsavedYard Yard;
    if (!Yard.Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Yard.Open(Config);
    REQUIRE(std::filesystem::exists(KeptFile));
    // What a crash leaves: the file as it was before the normal end deletes it.
    const std::filesystem::path Copy = ChatRoot.Path / "copy.json";
    std::filesystem::copy_file(KeptFile, Copy);
    Yard.Test.Session.Shutdown();
    CHECK_FALSE(std::filesystem::exists(KeptFile));
    std::filesystem::copy_file(Copy, KeptFile);
    REQUIRE(Yard.Test.Engine.LoadScene("engine://scenes/lookdev_day.scene.json"));

    REQUIRE(Yard.Test.Session.Initialize(Yard.Test.Commands, Config));
    REQUIRE(Yard.Test.Engine.StepFrames(3) == 3);
    REQUIRE(Yard.Test.Session.FindShellNode("dialog_discard").has_value());
    CHECK_FALSE(Yard.Test.Session.FindShellNode("dialog_cancel").has_value());

    SECTION("Escape does not answer; Restore opens the scene with the edits") {
        Yard.Test.Press(platform::KeyCode::Escape);
        REQUIRE(Yard.Test.Engine.StepFrames(2) == 2);
        Yard.ClickNode("dialog_confirm");
        CHECK(Yard.Test.Engine.GetLoadedScenePath() == YardPath);
        CHECK(Yard.GetX(YardPostUuid) == 1.0);
        CHECK(Yard.IsUnsaved(YardPostUuid));
        CHECK(Yard.IsUnsaved(YardLampUuid));
    }
    SECTION("Discard deletes them") {
        Yard.ClickNode("dialog_discard");
        CHECK(Yard.Test.Engine.GetLoadedScenePath() != YardPath);
        CHECK_FALSE(std::filesystem::exists(KeptFile));
    }
    CHECK_FALSE(Yard.Test.Session.FindShellNode("dialog_box").has_value());
}

TEST_CASE("plana::editor keeps the edits of a prefab window apart from the scene's", "[editor][unsaved_edits]") {
    const test::ScopedTemporaryDirectory ChatRoot("plana_editor_recover_prefab");
    CommandTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Engine.LoadScene("engine://prefabs/lookdev_night/lights.prefab.json"));
    REQUIRE(Test.Session.Initialize(
        Test.Commands,
        editor::EditorConfig{
            .StartPaused = true,
            .AiChatStateDirectory = platform::PathToUtf8(ChatRoot.Path / "ai_chat_2"),
            .KeepUnsavedEdits = true,
        }
    ));
    REQUIRE(Test.Commands.Invoke("entity_spawn", {{"name", "Extra"}}, agent::EditSource::Human()).has_value());
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(std::filesystem::exists(ChatRoot.Path / "ai_chat_2" / "unsaved_edits_engine.json"));
    CHECK_FALSE(std::filesystem::is_empty(ChatRoot.Path / "unsaved_window_edits"));
}

#endif
