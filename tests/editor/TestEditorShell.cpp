// The Editor shell (engine://ui/editor/shell.ui.json, plana::ui): the menu bar with the play controls and the fixed
// panel regions with their tabs and splitters, driven by clicks the way a person uses them.

#include <catch2/catch_test_macros.hpp>

#if !defined(PLANA_HEADLESS_ONLY)
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestAgentTools.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct PanelProbeParams {
    static constexpr std::string_view TuningName = "panel_probe";
    i32 Amount = 1;
    mutable u32 Reads = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = [] {
            auto Type = core::TypeBuilder<PanelProbeParams>("PanelProbeParams", "Tuning panel probe")
                            .Field("Amount", &PanelProbeParams::Amount)
                            .Build();
            auto& Read = Type.Fields.front().ReadJson;
            Read = [Original = Read](const void* Instance) {
                ++static_cast<const PanelProbeParams*>(Instance)->Reads;
                return Original(Instance);
            };
            return Type;
        }();
        return Descriptor;
    }
};

struct ShellTestEditor {
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    ShellTestEditor() {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-editor-shell-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        Started = Engine.Initialize(Config).has_value();
    }

    ~ShellTestEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    ShellTestEditor(const ShellTestEditor&) = delete;
    ShellTestEditor& operator=(const ShellTestEditor&) = delete;

    [[nodiscard]] ui::UiNodeRect Node(std::string_view Name) const {
        const std::optional<ui::UiNodeRect> Found = Session.FindShellNode(Name);
        INFO(Name);
        REQUIRE(Found.has_value());
        return Found.value_or(ui::UiNodeRect{});
    }

    static core::Vec2 Center(const ui::UiNodeRect& Rect) {
        return Rect.MinPixels + (Rect.SizePixels * 0.5f);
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

    // A point on the slider of the selected entity's Exposure.ev100 in the Inspector: it lies between the label (40% of
    // the row) and the number field at the row's right end.
    [[nodiscard]] core::Vec2 OnExposureSlider(world::EntityId Entity, f32 Part) {
        u32 Row = 1;  // under the component's header
        for (const world::IComponentPool* Pool : Engine.GetWorld().GetEntityComponentPools(Entity)) {
            const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
            if (Component.Name == world::ExposureComponent::DescribeType().Name) {
                break;
            }
            Row += 1u + static_cast<u32>(Component.Fields.size());
        }
        const ui::UiNodeRect List = Node("inspector_rows");
        return List.MinPixels + core::Vec2{List.SizePixels.x * Part, (24.0f * static_cast<f32>(Row)) + 12.0f};
    }

    // What an edit changes: every entity's saved fields by uuid, the unsaved scene edits and the undo steps.
    [[nodiscard]] core::Json CaptureEdits() {
        const world::World& World = Engine.GetWorld();
        core::Json Entities = core::Json::MakeObject();
        for (const world::EntityId Entity : World.GetAliveEntitiesSorted()) {
            Entities[World.GetUuid(Entity).ToString()] = World.SerializeEntity(Entity);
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

TEST_CASE("plana::editor tuning rows refresh on registration, edits and session restart", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan device for the editor tuning panel");
    }
    auto& World = Test.Engine.GetWorld();
    const editor::EditorConfig Config{.StartPaused = true};
    REQUIRE(Test.Session.Initialize(Test.Commands, Config));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    World.RegisterTuning<PanelProbeParams>();
    const auto& Probe = World.GetTuning<PanelProbeParams>();
    Probe.Reads = 0;
    REQUIRE(Test.Engine.StepFrames(3) == 3);
    CHECK(Probe.Reads == 1u);
    REQUIRE(World.PatchTuning(PanelProbeParams::TuningName, core::Json{{"amount", 7}}));
    Probe.Reads = 0;
    REQUIRE(Test.Engine.StepFrames(3) == 3);
    CHECK(Probe.Amount == 7);
    CHECK(Probe.Reads == 1u);
    Test.Session.Shutdown();
    REQUIRE(Test.Session.Initialize(Test.Commands, Config));
    Probe.Reads = 0;
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Probe.Reads == 1u);
}

TEST_CASE("plana::editor shell lays out the menu bar and one page per region", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const ui::UiNodeRect Bar = Test.Node("menu_bar");
    CHECK(Bar.MinPixels == core::Vec2{0.0f, 0.0f});
    CHECK(Bar.SizePixels.x == 1280.0f);
    for (const std::string_view Page :
         {"page_hierarchy", "page_viewport", "page_inspector", "page_tuning", "page_diagnostics", "page_ai_chat"}) {
        const ui::UiNodeRect Rect = Test.Node(Page);
        CHECK(Rect.MinPixels.y > Bar.SizePixels.y);
        CHECK(Rect.SizePixels.x > 100.0f);
        CHECK(Rect.SizePixels.y > 100.0f);
    }
    CHECK_FALSE(Test.Session.FindShellNode("page_performance").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("menu_scene_popup").has_value());
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Editing);
}

TEST_CASE("plana::editor shell play button plays and pauses, the stop button stops", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    Test.Click(ShellTestEditor::Center(Test.Node("play_pause")));
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Playing);

    Test.Click(ShellTestEditor::Center(Test.Node("play_pause")));
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Paused);

    Test.Click(ShellTestEditor::Center(Test.Node("stop")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Editing);
}

TEST_CASE("plana::editor shell menus open on click and close on a click elsewhere", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const core::Vec2 OnInspector = ShellTestEditor::Center(Test.Node("page_inspector"));

    const ui::UiNodeRect Scene = Test.Node("menu_scene");
    Test.Click(ShellTestEditor::Center(Scene));
    const ui::UiNodeRect Popup = Test.Node("menu_scene_popup");
    CHECK(Popup.MinPixels == Scene.MinPixels + core::Vec2{0.0f, Scene.SizePixels.y});
    CHECK(Popup.SizePixels.y > 24.0f * 4.0f);

    Test.Click(OnInspector);
    CHECK_FALSE(Test.Session.FindShellNode("menu_scene_popup").has_value());
    REQUIRE(Test.Engine.StepFrames(3) == 3);
    Test.Click(ShellTestEditor::Center(Scene));
    CHECK(Test.Node("menu_scene_popup").SizePixels == Popup.SizePixels);
}

TEST_CASE("plana::editor shell tabs switch pages and splitters resize regions", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    Test.Click(ShellTestEditor::Center(Test.Node("tab_performance")));
    CHECK(Test.Session.FindShellNode("page_performance").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("page_diagnostics").has_value());

    Test.Session.BringContentBrowserToFront();
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Session.FindShellNode("page_content_browser").has_value());
    CHECK(Test.Session.IsContentBrowserShown());
    Test.Click(ShellTestEditor::Center(Test.Node("tab_diagnostics")));
    CHECK_FALSE(Test.Session.IsContentBrowserShown());
    CHECK(Test.Session.FindShellNode("diagnostics_rows").has_value());

    const f32 Width = Test.Node("page_hierarchy").SizePixels.x;
    const core::Vec2 Grip = ShellTestEditor::Center(Test.Node("split_left"));
    Test.Pointer(Grip, true, true);
    Test.Pointer(Grip + core::Vec2{80.0f, 0.0f}, true, false);
    Test.Pointer(Grip + core::Vec2{80.0f, 0.0f}, false, true);
    CHECK(Test.Node("page_hierarchy").SizePixels.x == Width + 80.0f);
}

TEST_CASE("plana::editor Scene Hierarchy rows select and deselect entities", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const std::vector<world::EntityId> Entities = Test.Engine.GetWorld().GetAliveEntitiesSorted();
    REQUIRE(Entities.size() > 2u);
    CHECK(Test.Session.GetSelectedEntity() == Entities.front());

    // Rows are 22 px tall from the list's top.
    const ui::UiNodeRect Rows = Test.Node("hierarchy_rows");
    const core::Vec2 SecondRow = Rows.MinPixels + core::Vec2{40.0f, 22.0f + 11.0f};
    Test.Click(SecondRow);
    CHECK(Test.Session.GetSelectedEntity() == Entities[1]);

    Test.Click(SecondRow);
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());

    Test.Click(SecondRow);
    Test.Click(ShellTestEditor::Center(Test.Node("deselect")));
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());
}

TEST_CASE("plana::editor hierarchy keeps the click target with a recycled row", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan device for the hierarchy test");
    }
    Test.Engine.ClearWorldScene("empty");
    auto& World = Test.Engine.GetWorld();
    const auto First = World.Spawn("first");
    const auto Old = World.Spawn("second");
    REQUIRE(First.Index < Old.Index);
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    REQUIRE(World.Despawn(Old));
    const auto Replacement = World.Spawn("second");
    REQUIRE(Replacement.Index == Old.Index);
    REQUIRE(Replacement.Generation != Old.Generation);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(Test.Node("hierarchy_rows").MinPixels + core::Vec2{40.0f, 33.0f});
    CHECK(Test.Session.GetSelectedEntity() == Replacement);
}

TEST_CASE("plana::editor Inspector rows edit a field and close a component", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = World.Spawn("inspector_probe");
    World.AddOrReplace<world::VisibilityComponent>(Probe, world::VisibilityComponent{});
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // The rows as the Inspector lists them: per component a header, then one row per field.
    u32 HeaderRow = 0;
    u32 Row = 0;
    for (const world::IComponentPool* Pool : World.GetEntityComponentPools(Probe)) {
        const core::TypeDescriptor& Component = Pool->GetTypeDescriptor();
        if (Component.Name == world::VisibilityComponent::DescribeType().Name) {
            HeaderRow = Row;
            break;
        }
        Row += 1u + static_cast<u32>(Component.Fields.size());
    }
    // Rows are 24 px tall. The enum row's dropdown fills its right part, 20 px tall in the middle of the row; its
    // options open under it, 22 px each, after the popup's 1 px border and 2 px padding.
    const ui::UiNodeRect List = Test.Node("inspector_rows");
    const auto RowY = [&List](u32 Index) {
        return List.MinPixels.y + (24.0f * static_cast<f32>(Index)) + 12.0f;
    };
    const f32 ValueX = List.MinPixels.x + List.SizePixels.x - 16.0f;
    const core::Vec2 Open{ValueX, RowY(HeaderRow + 1u)};
    const core::Vec2 VisibleOption{ValueX, Open.y + 10.0f + 3.0f + 22.0f + 11.0f};

    Test.Click(Open);
    Test.Click(VisibleOption);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.Get<world::VisibilityComponent>(Probe).Value == world::Visibility::Visible);

    // With the component closed, its rows are gone: the same clicks choose nothing.
    Test.Click(core::Vec2{List.MinPixels.x + 40.0f, RowY(HeaderRow)});
    Test.Click(Open);
    Test.Click(VisibleOption + core::Vec2{0.0f, 22.0f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.Get<world::VisibilityComponent>(Probe).Value == world::Visibility::Visible);
}

TEST_CASE("plana::editor a slider drag is one undo step and keeps agents off the entity", "[editor][shell][undo]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = Test.SpawnCamera("drag_probe");
    const f32 Start = World.Get<world::ExposureComponent>(Probe).Ev100;
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const auto Ev100 = [&] {
        return World.Get<world::ExposureComponent>(Probe).Ev100;
    };
    const agent::EditSource Agent = agent::EditSource::Agent("test");
    const core::Json Rename{{"uuid", World.GetUuid(Probe).ToString()}, {"set_name", "taken"}};

    Test.Pointer(Test.OnExposureSlider(Probe, 0.5f), true, true);
    const f32 Pressed = Ev100();
    Test.Pointer(Test.OnExposureSlider(Probe, 0.6f), true, false);
    const f32 Dragged = Ev100();
    CHECK(Pressed != Start);
    CHECK(Dragged > Pressed);
    CHECK_FALSE(Test.Commands.Invoke("entity_patch", Rename, Agent).has_value());
    Test.Pointer(Test.OnExposureSlider(Probe, 0.6f), false, true);
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == 1u);

    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Ev100() == Start);
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyY, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Ev100() == Dragged);
    CHECK(Test.Commands.Invoke("entity_patch", Rename, Agent).has_value());
}

TEST_CASE("plana::editor and MCP make the same edit the same way", "[editor][shell][undo][mcp]") {
    ShellTestEditor Test;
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
    ShellTestEditor Test;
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

    // F2 opens the rename dialog with the name in its field; Enter keeps it.
    Test.Press(platform::KeyCode::F2);
    Test.Press(platform::KeyCode::Enter);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == 2u);

    u32 AdvancedFrames = 0;  // frames whose tick moved time on: a paused simulation's ticks do not
    (void)Test.Engine.RegisterFrameHook(runtime::FrameHookPoint::BeforeRender, [&](const runtime::FrameContext&) {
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

TEST_CASE("plana::editor Performance graph bars pick a frame to break down", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(4) == 4);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_performance")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("report_button").has_value());

    const ui::UiNodeRect Graph = Test.Node("frame_graph");
    Test.Click(Graph.MinPixels + core::Vec2{3.0f, Graph.SizePixels.y * 0.5f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    REQUIRE(Test.Session.FindShellNode("report_button").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("tab_diagnostics")));
    CHECK_FALSE(Test.Session.FindShellNode("frame_graph").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("tab_performance")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("report_button")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("report_button").has_value());
}

TEST_CASE("plana::editor Content Browser tile dragged onto the 3D Viewport spawns its prefab", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    Test.Session.BringContentBrowserToFront();
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    // Engine prefabs are listed once the page's checkbox is ticked.
    Test.Click(ShellTestEditor::Center(Test.Node("content_engine")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const usize Before = Test.Engine.GetWorld().GetAliveEntitiesSorted().size();
    const core::Vec2 Tile = ShellTestEditor::Center(Test.Node("tile"));
    const core::Vec2 View = ShellTestEditor::Center(Test.Node("viewport_image"));
    Test.Pointer(Tile, true, true);
    Test.Pointer(Tile + core::Vec2{20.0f, 0.0f}, true, false);
    Test.Pointer(View, true, false);
    Test.Pointer(View, false, true);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Engine.GetWorld().GetAliveEntitiesSorted().size() > Before);
}

TEST_CASE("plana::editor Load from path dialog waits for a path and Escape closes it", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());

    // Each Scene menu item is a 24 px row under a 7 px separator slot; "Load from path..." is the second, below the
    // popup's 1 px border and 4 px padding.
    Test.Click(ShellTestEditor::Center(Test.Node("menu_scene")));
    const ui::UiNodeRect Popup = Test.Node("menu_scene_popup");
    Test.Click(Popup.MinPixels + core::Vec2{40.0f, 1.0f + 4.0f + 31.0f + 7.0f + 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Session.FindShellNode("dialog_box").has_value());
    CHECK(Test.Session.FindShellNode("dialog_field").has_value());

    // Without a path the Load button does nothing.
    Test.Click(ShellTestEditor::Center(Test.Node("dialog_confirm")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Session.FindShellNode("dialog_box").has_value());

    platform::InputFrame Escape{};
    Escape.SetKeyDown(platform::KeyCode::Escape, true);
    Escape.RecordKeyEvent(platform::KeyCode::Escape, true);
    Test.Engine.GetPlatform().InjectInput(Escape);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());
}

TEST_CASE("plana::editor Shortcuts window lists the keys and closes with its button", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::F1);
    REQUIRE(Test.Engine.StepFrames(3) == 3);
    REQUIRE(Test.Session.IsShortcutsWindowOpen());
    CHECK(Test.Node("shortcuts_rows").SizePixels.y > 100.0f);

    Test.Click(ShellTestEditor::Center(Test.Node("shortcuts_close")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.IsShortcutsWindowOpen());
    CHECK_FALSE(Test.Session.FindShellNode("shortcuts_window").has_value());
}

TEST_CASE("plana::editor Performance graph fits recent bars to its width and picks recent frames", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    REQUIRE(Test.Engine.StepFrames(580) == 580);
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    Test.Click(ShellTestEditor::Center(Test.Node("tab_performance")));
    const ui::UiNodeRect Graph = Test.Node("frame_graph");
    CHECK(Graph.SizePixels.x > 200.0f);
    CHECK(Test.Node("bar").SizePixels.x >= 3.0f);

    // The leftmost bar is the oldest shown bar, not the oldest in FrameHistory: it stays in the 600-frame ring buffer
    // while 30 new frames push the earliest history samples out.
    Test.Click(Graph.MinPixels + core::Vec2{2.0f, Graph.SizePixels.y * 0.5f});
    REQUIRE(Test.Session.FindShellNode("report_button").has_value());
    REQUIRE(Test.Engine.StepFrames(30) == 30);
    CHECK(Test.Session.FindShellNode("report_button").has_value());

    const core::Vec2 Grip = ShellTestEditor::Center(Test.Node("split_chat"));
    Test.Pointer(Grip, true, true);
    Test.Pointer(Grip + core::Vec2{120.0f, 0.0f}, true, false);
    Test.Pointer(Grip + core::Vec2{120.0f, 0.0f}, false, true);
    CHECK(Test.Node("frame_graph").SizePixels.x == Graph.SizePixels.x + 120.0f);
    CHECK(Test.Node("bar").SizePixels.x >= 3.0f);

    Test.Click(ShellTestEditor::Center(Test.Node("report_button")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("report_button").has_value());
}

#endif
