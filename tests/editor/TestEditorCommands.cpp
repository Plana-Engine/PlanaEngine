// Editor keys and panels run the same registered commands agents call (agent::EditorCommandRegistry): the same edit by
// a person and over MCP leaves the same world, unsaved scene edits and undo steps.

#include <catch2/catch_test_macros.hpp>

#if !defined(PLANA_HEADLESS_ONLY)
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "TestAgentTools.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Uuid.h"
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

struct CommandTestEditor {
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    CommandTestEditor() {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-editor-commands-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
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

#endif
