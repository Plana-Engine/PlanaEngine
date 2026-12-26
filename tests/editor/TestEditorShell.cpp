// The Editor shell (engine://editor/ui/shell.ui.json, plana::ui): the menu bar with the play controls, the fixed
// panel regions with their tabs and splitters, and the status bar, driven by clicks the way a person uses them.

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "FieldRows.h"
#include "InputRows.h"
#include "TestDetailsRows.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/agent/UndoStack.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/editor/EditorApp.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/PostProcessVolume.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

#if !defined(PLANA_TEST_CLI_PATH)
#define PLANA_TEST_CLI_PATH "plana"
#endif

using namespace plana;

namespace {

struct PanelProbeParams {
    static constexpr std::string_view TuningName = "panel_probe";
    i32 Amount = 1;
    mutable u32 Reads = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = [] {
            auto Type = core::TypeBuilder<PanelProbeParams>("Tuning panel probe")
                            .Field("Amount", &PanelProbeParams::Amount)
                            .Build();
            auto& Read = Type.Fields.front().ReadJson;
            Read = [Original = Read](const void* Instance, core::FieldFilter Filter) {
                ++static_cast<const PanelProbeParams*>(Instance)->Reads;
                return Original(Instance, Filter);
            };
            return Type;
        }();
        return Descriptor;
    }
};

struct ColorProbeParams {
    static constexpr std::string_view TuningName = "color_probe";
    core::Vec3 Tint{0.2f, 0.4f, 0.6f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ColorProbeParams>("Color probe")
                                                           .Field("Tint", &ColorProbeParams::Tint)
                                                           .LinearColor()
                                                           .Build();
        return Descriptor;
    }
};

struct ShellTestEditor {
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    explicit ShellTestEditor(
        const std::string& GameContentRoot = {},
        u32 FixedTickHz = core::DefaultFixedTickHz,
        const std::string& CaptureDirectory = {}
    ) {
        runtime::RuntimeConfig Config{};
        Config.GameContentRootDirectory = GameContentRoot;
        Config.CaptureDirectory = CaptureDirectory;
        Config.InstanceName = "plana-editor-shell-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        Config.Project.FixedTickHz = FixedTickHz;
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

    void CtrlClick(core::Vec2 At) {
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = At;
            Frame.SetKeyDown(platform::KeyCode::LeftControl, true);
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            REQUIRE(Engine.StepFrames(1) == 1);
        }
    }

    void Press(platform::KeyCode Key, std::initializer_list<platform::KeyCode> Held = {}) {
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            for (const platform::KeyCode Modifier : Held) {
                Frame.SetKeyDown(Modifier, Down);
            }
            Frame.SetKeyDown(Key, Down);
            Frame.RecordKeyEvent(Key, Down);
            Engine.GetPlatform().InjectInput(Frame);
            REQUIRE(Engine.StepFrames(1) == 1);
        }
    }

    void OpenProjectSettings() {
        Press(platform::KeyCode::Comma, {platform::KeyCode::LeftControl, platform::KeyCode::LeftShift});
        REQUIRE(Session.IsProjectSettingsOpen());
        REQUIRE(Engine.StepFrames(1) == 1);
    }

    void SearchProjectSettings(std::string_view Text) {
        Click(Center(Node("project_settings_search")));
        Engine.GetPlatform().InjectTextInput(std::string(Text));
        REQUIRE(Engine.StepFrames(2) == 2);
    }

    // The window's categories in their order: Rendering, Input, ... Rows are 26 px tall.
    void PickProjectCategory(usize Row) {
        Click(Node("project_categories").MinPixels + core::Vec2{40.0f, (26.0f * static_cast<f32>(Row)) + 13.0f});
        REQUIRE(Engine.StepFrames(1) == 1);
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
    Test.OpenProjectSettings();
    Test.SearchProjectSettings("amount");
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
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.OpenProjectSettings();
    Probe.Reads = 0;
    Test.SearchProjectSettings("amount");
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
    for (const std::string_view Page : {"page_outliner", "page_details", "page_ai_chat"}) {
        const ui::UiNodeRect Rect = Test.Node(Page);
        CHECK(Rect.MinPixels.y > Bar.SizePixels.y);
        CHECK(Rect.SizePixels.x > 100.0f);
        CHECK(Rect.SizePixels.y > 100.0f);
    }
    // The Main Toolbar spans the width under the menu bar; the view has no tab row and starts right under it.
    const ui::UiNodeRect Toolbar = Test.Node("toolbar");
    CHECK(Toolbar.MinPixels.y == Bar.SizePixels.y);
    CHECK(Toolbar.SizePixels.x == 1280.0f);
    const ui::UiNodeRect View = Test.Node("page_viewport");
    CHECK(View.MinPixels.y == Toolbar.MinPixels.y + Toolbar.SizePixels.y);
    CHECK(View.SizePixels.x > 100.0f);
    CHECK(View.SizePixels.y > 100.0f);
    CHECK_FALSE(Test.Session.FindShellNode("page_content_browser").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("page_profiler").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("page_env_mixer").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("project_settings_window").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("menu_file_popup").has_value());
    // The status bar spans the bottom edge under the regions.
    const ui::UiNodeRect Status = Test.Node("status_bar");
    CHECK(Status.SizePixels.x == 1280.0f);
    CHECK(Status.MinPixels.y > Test.Node("page_ai_chat").MinPixels.y);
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

TEST_CASE(
    "plana::editor Timeline tab rewinds a paused play by its ruler, its step buttons and F7",
    "[editor][shell][rewind][slow]"
) {
    // Every frame draws one tick, so the fewest ticks a second play 40 s in the fewest drawn frames.
    ShellTestEditor Test({}, runtime::MinFixedTickHz);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("timeline_scrub").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("tab_timeline")));
    REQUIRE(Test.Session.FindShellNode("timeline_scrub").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("timeline_scroll").has_value());

    // A play longer than the 30 s one width of the tracks shows.
    constexpr f64 WindowSec = 30.0;
    const f64 TickSec = Test.Engine.GetConfig().GetFixedTimestepSec();
    Test.Click(ShellTestEditor::Center(Test.Node("timeline_play")));
    REQUIRE(Test.Session.GetPlayState() == editor::EditorPlayState::Playing);
    for (u32 Frame = 0; Frame < 2600 && Test.Engine.GetRewindTimeline().LengthSec < 40.0; ++Frame) {
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    }
    Test.Click(ShellTestEditor::Center(Test.Node("timeline_play")));
    REQUIRE(Test.Session.GetPlayState() == editor::EditorPlayState::Paused);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const f64 PlayedSec = Test.Engine.GetRewindTimeline().LengthSec;
    REQUIRE(PlayedSec >= 40.0);
    CHECK(Test.Session.FindShellNode("timeline_scroll").has_value());

    const auto SettleRewind = [&Test] {
        for (u32 Frame = 0; Frame < 60 && (Frame == 0 || Test.Engine.GetRewindTimeline().Seeking); ++Frame) {
            REQUIRE(Test.Engine.StepFrames(1) == 1);
        }
    };
    const auto NowSec = [&Test] {
        return Test.Engine.GetRewindTimeline().CurrentSec;
    };
    // A place on the ruler: its fraction of the shown window, between the half-thumb insets at both ends.
    const ui::UiNodeRect Ruler = Test.Node("timeline_scrub");
    const auto OnRuler = [&Ruler](f64 Fraction) {
        return core::Vec2{
            Ruler.MinPixels.x + 1.0f + (static_cast<f32>(Fraction) * (Ruler.SizePixels.x - 2.0f)),
            Ruler.MinPixels.y + (Ruler.SizePixels.y * 0.5f)
        };
    };
    const f64 PixelSec = WindowSec / static_cast<f64>(Ruler.SizePixels.x - 2.0f);

    // The window followed the play to its end: the middle of the ruler is 15 s before the end.
    f64 WindowStartSec = PlayedSec - WindowSec;
    Test.Click(OnRuler(0.5));
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(WindowStartSec + 15.0).margin(PixelSec + TickSec));
    CHECK(Test.Engine.GetRewindTimeline().LengthSec == PlayedSec);
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Paused);
    CHECK(Test.Engine.IsSimulationPaused());
    // The red line over the tracks stands where the ruler's playhead is.
    const ui::UiNodeRect Area = Test.Node("timeline_playhead_area");
    CHECK(Area.MinPixels.x == Catch::Approx(Ruler.MinPixels.x + 1.0f).margin(0.5));
    CHECK(Area.SizePixels.x == Catch::Approx(Ruler.SizePixels.x - 2.0f).margin(0.5));
    const f32 Place = static_cast<f32>((NowSec() - WindowStartSec) / WindowSec);
    CHECK(
        Test.Node("timeline_playhead").MinPixels.x + 1.0f ==
        Catch::Approx(Area.MinPixels.x + (Area.SizePixels.x * Place)).margin(1.0)
    );

    // The mouse wheel over the page moves the window 3 s a step toward the start.
    platform::InputFrame Wheel{};
    Wheel.PointerPosition = ShellTestEditor::Center(Test.Node("page_timeline"));
    Wheel.ScrollDelta = 2.0f;
    Test.Engine.GetPlatform().InjectInput(Wheel);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    WindowStartSec -= 6.0;
    Test.Click(OnRuler(0.5));
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(WindowStartSec + 15.0).margin(PixelSec + TickSec));

    // While the ruler is held, the scene already shows each moment the pointer passes, before it lets go.
    Test.Pointer(OnRuler(0.25), true, true);
    for (u32 Frame = 0; Frame < 10; ++Frame) {
        Test.Pointer(OnRuler(0.25), true, false);
    }
    CHECK(NowSec() == Catch::Approx(WindowStartSec + 7.5).margin(PixelSec + TickSec));
    for (u32 Frame = 0; Frame < 10; ++Frame) {
        Test.Pointer(OnRuler(0.75), true, false);
    }
    CHECK(NowSec() == Catch::Approx(WindowStartSec + 22.5).margin(PixelSec + TickSec));
    Test.Pointer(OnRuler(0.75), false, true);
    SettleRewind();
    const f64 Rewound = NowSec();
    CHECK(Rewound == Catch::Approx(WindowStartSec + 22.5).margin(PixelSec + TickSec));

    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::F7);
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(Rewound - TickSec).margin(1.0e-6));

    Test.Click(ShellTestEditor::Center(Test.Node("timeline_step_forward")));
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(Rewound).margin(1.0e-6));

    Test.Click(ShellTestEditor::Center(Test.Node("timeline_step_back")));
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(Rewound - TickSec).margin(1.0e-6));

    // Going to the start brings the start into view: the ruler's middle is then 15 s.
    Test.Click(ShellTestEditor::Center(Test.Node("timeline_to_start")));
    SettleRewind();
    CHECK(NowSec() == 0.0);
    Test.Click(OnRuler(0.5));
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(15.0).margin(PixelSec + TickSec));

    Test.Click(ShellTestEditor::Center(Test.Node("timeline_to_end")));
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(PlayedSec).margin(1.0e-6));
    CHECK(Test.Engine.GetRewindTimeline().LengthSec == PlayedSec);
    CHECK(Test.Engine.IsSimulationPaused());

    // F9 inside the recorded play goes one tick on, and keeps what comes after.
    Test.Click(ShellTestEditor::Center(Test.Node("timeline_to_start")));
    SettleRewind();
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::F9);
    SettleRewind();
    CHECK(NowSec() == Catch::Approx(TickSec).margin(1.0e-6));
    CHECK(Test.Engine.GetRewindTimeline().LengthSec == PlayedSec);
}

TEST_CASE("plana::editor Timeline tab plays and scrubs a cutscene before play", "[editor][shell][sequence]") {
    const test::ScopedTemporaryDirectory GameRoot{"plana_editor_cutscene_test"};
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::filesystem::create_directories(GameRoot.Path / "sequences");
    std::ofstream(GameRoot.Path / "scenes/cutscene.scene.json")
        << R"({"schema_version": 5, "scene_name": "cutscene", "entities": [
            {"name": "ShotCamera", "components": {
                "Transform": {"position": [9.0, 9.0, 9.0]},
                "Camera": {"is_active": false, "order": 1}, "Projection": {"fov_y_deg": 45.0}}},
            {"name": "Cutscene", "components": {
                "Transform": {},
                "SequencePlayer": {
                    "sequence": "game://sequences/cutscene.sequence.json",
                    "bindings": {"Camera": "ShotCamera"}}}}]})";
    std::ofstream(GameRoot.Path / "sequences/cutscene.sequence.json")
        << R"({"schema_version": 1, "tracks": [{"name": "Camera", "type": "Camera", "keys": [
            {"time_sec": 0.0, "position": [0, 0, 0], "fov_y_deg": 20},
            {"time_sec": 2.0, "position": [2, 0, 0], "fov_y_deg": 60}]}]})";
    ShellTestEditor Test(GameRoot.Path.generic_string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.LoadScene("game://scenes/cutscene.scene.json"));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_timeline")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);

    const world::World& World = Test.Engine.GetWorld();
    const auto CameraX = [&World] {
        return World.Get<world::TransformComponent>(World.FindEntityByName("ShotCamera"))
            .Position.ToCameraRelative(core::WorldPosition64{})
            .x;
    };
    const auto ViewX = [&Test] {
        return Test.Engine.TryGetRenderer()->GetRenderCamera().WorldOrigin.ToCameraRelative(core::WorldPosition64{}).x;
    };
    const ui::UiNodeRect Ruler = Test.Node("timeline_scrub");
    const auto OnRuler = [&Ruler](f32 Fraction) {
        return Ruler.MinPixels + (Ruler.SizePixels * core::Vec2{Fraction, 0.5f});
    };

    // The scene follows the held pointer in both directions, and the view looks through the cutscene's camera.
    Test.Pointer(OnRuler(0.75f), true, true);
    Test.Pointer(OnRuler(0.75f), true, false);
    CHECK(CameraX() == Catch::Approx(1.5f).margin(0.02));
    Test.Pointer(OnRuler(0.25f), true, false);
    Test.Pointer(OnRuler(0.25f), true, false);
    CHECK(CameraX() == Catch::Approx(0.5f).margin(0.02));
    Test.Pointer(OnRuler(0.25f), false, true);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(ViewX() == Catch::Approx(CameraX()).margin(1.0e-4));
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Editing);

    Test.Click(ShellTestEditor::Center(Test.Node("timeline_play")));
    REQUIRE(Test.Engine.StepFrames(30) == 30);
    CHECK(CameraX() > 0.7f);
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Editing);
    Test.Click(ShellTestEditor::Center(Test.Node("timeline_play")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const f32 HeldX = CameraX();
    REQUIRE(Test.Engine.StepFrames(5) == 5);
    CHECK(CameraX() == HeldX);

    // With the camera button off the view is the Editor's own again, while the cutscene still moves.
    Test.Click(ShellTestEditor::Center(Test.Node("timeline_camera")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const f32 FreeX = ViewX();
    const f32 FreeFov = Test.Engine.TryGetRenderer()->GetRenderCamera().FovYRadians;
    Test.Click(ShellTestEditor::Center(Test.Node("timeline_to_end")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(CameraX() == Catch::Approx(2.0f));
    CHECK(ViewX() == FreeX);
    CHECK(Test.Engine.TryGetRenderer()->GetRenderCamera().FovYRadians == FreeFov);

    Test.Click(ShellTestEditor::Center(Test.Node("stop")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(CameraX() == 9.0f);
}

TEST_CASE("plana::editor shell menus open on click and close on a click elsewhere", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const core::Vec2 OnInspector = ShellTestEditor::Center(Test.Node("page_details"));

    const ui::UiNodeRect Scene = Test.Node("menu_file");
    Test.Click(ShellTestEditor::Center(Scene));
    const ui::UiNodeRect Popup = Test.Node("menu_file_popup");
    CHECK(Popup.MinPixels == Scene.MinPixels + core::Vec2{0.0f, Scene.SizePixels.y});
    CHECK(Popup.SizePixels.y > 24.0f * 4.0f);

    Test.Click(OnInspector);
    CHECK_FALSE(Test.Session.FindShellNode("menu_file_popup").has_value());
    REQUIRE(Test.Engine.StepFrames(3) == 3);
    Test.Click(ShellTestEditor::Center(Scene));
    CHECK(Test.Node("menu_file_popup").SizePixels == Popup.SizePixels);
}

TEST_CASE("plana::editor Escape closes an open menu before the window under it", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.OpenProjectSettings();
    Test.Click(ShellTestEditor::Center(Test.Node("menu_file")));
    REQUIRE(Test.Session.FindShellNode("menu_file_popup").has_value());
    Test.Session.SelectEntity(Test.Engine.GetWorld().GetAliveEntitiesSorted().front());
    const world::EntityId Selected = Test.Session.GetSelectedEntity();

    // Not a shortcut while the menu is open.
    Test.Press(platform::KeyCode::Delete);
    CHECK(Test.Session.GetSelectedEntity() == Selected);

    Test.Press(platform::KeyCode::Escape);
    CHECK_FALSE(Test.Session.FindShellNode("menu_file_popup").has_value());
    CHECK(Test.Session.IsProjectSettingsOpen());
    Test.Press(platform::KeyCode::Escape);
    CHECK_FALSE(Test.Session.IsProjectSettingsOpen());
}

TEST_CASE("plana::editor a click in a window does not reach the 3D view behind it", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Session.SelectEntity(Test.Engine.GetWorld().GetAliveEntitiesSorted().front());
    const world::EntityId Selected = Test.Session.GetSelectedEntity();
    REQUIRE(Selected.IsValid());
    using enum platform::KeyCode;
    const std::array<std::pair<std::string_view, std::function<void()>>, 3> Windows = {{
        {"project_settings_window",
         [&Test] {
             Test.OpenProjectSettings();
         }},
        {"preferences_window",
         [&Test] {
             Test.Press(Comma, {LeftControl});
         }},
        {"help_window", [&Test] {
             Test.Press(F1);
         }},
    }};
    for (const auto& [Window, Open] : Windows) {
        INFO(Window);
        Open();
        const ui::UiNodeRect Rect = Test.Node(Window);
        for (const f32 Along : {0.02f, 0.35f, 0.5f, 0.98f}) {
            Test.Click(Rect.MinPixels + (Rect.SizePixels * core::Vec2{Along, 0.995f}));
        }
        CHECK(Test.Session.GetSelectedEntity() == Selected);
        CHECK_FALSE(Test.Session.IsViewportFocused());
    }
}

TEST_CASE("plana::editor Create menu spawns an entity and the toolbar undoes and redoes it", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    world::World& World = Test.Engine.GetWorld();
    const usize Before = World.GetAliveEntityCount();

    // Each menu item is a 24 px row under a 7 px separator slot; Cube is the second, below the popup's 1 px border
    // and 4 px padding.
    Test.Click(ShellTestEditor::Center(Test.Node("menu_create")));
    const ui::UiNodeRect Popup = Test.Node("menu_create_popup");
    Test.Click(Popup.MinPixels + core::Vec2{40.0f, 1.0f + 4.0f + 31.0f + 7.0f + 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const world::EntityId Cube = Test.Session.GetSelectedEntity();
    REQUIRE(World.IsAlive(Cube));
    CHECK(World.GetAliveEntityCount() == Before + 1u);
    CHECK(World.Get<world::NameComponent>(Cube).Name == "Cube");
    CHECK(World.Get<world::MeshComponent>(Cube).MeshAssetPath.GetPath() == "engine://primitives/box");
    const core::Uuid Id = World.GetUuid(Cube);

    Test.Click(ShellTestEditor::Center(Test.Node("toolbar_undo")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(World.IsAlive(World.FindEntityByUuid(Id)));
    CHECK(World.GetAliveEntityCount() == Before);
    Test.Click(ShellTestEditor::Center(Test.Node("toolbar_redo")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.IsAlive(World.FindEntityByUuid(Id)));
}

TEST_CASE("plana::editor every Create menu item spawns its entity", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    world::World& World = Test.Engine.GetWorld();

    // Rows start under the popup's border and padding; a row that starts a group has a separator line above it.
    constexpr std::array<std::string_view, 13> Names = {
        "Entity",
        "Cube",
        "Sphere",
        "Cylinder",
        "Cone",
        "Capsule",
        "Plane",
        "Ramp",
        "Point Light",
        "Spot Light",
        "Rect Light",
        "Directional Light",
        "Camera",
    };
    std::vector<std::string> MadeMeshes;
    for (usize Row = 0; Row < Names.size(); ++Row) {
        Test.Click(ShellTestEditor::Center(Test.Node("menu_create")));
        const ui::UiNodeRect Popup = Test.Node("menu_create_popup");
        const f32 Top = 1.0f + 4.0f + (31.0f * static_cast<f32>(Row)) + 7.0f + 12.0f;
        Test.Click(Popup.MinPixels + core::Vec2{40.0f, Top});
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        INFO(Names[Row]);
        const world::EntityId Made = Test.Session.GetSelectedEntity();
        REQUIRE(World.IsAlive(Made));
        CHECK(World.Get<world::NameComponent>(Made).Name == Names[Row]);
        const auto* const Mesh = World.TryGet<world::MeshComponent>(Made);
        CHECK(World.Has<physics::ColliderComponent>(Made) == (Mesh != nullptr));
        if (Mesh != nullptr) {
            MadeMeshes.push_back(Mesh->MeshAssetPath.GetPath());
        }
    }
    CHECK_THAT(MadeMeshes, Catch::Matchers::UnorderedRangeEquals(asset::BuiltinPrimitiveMeshPaths));
}

TEST_CASE("plana::editor play options drop-down changes the play speed", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // Slower, Faster, Normal Speed: Faster is the second row.
    Test.Click(ShellTestEditor::Center(Test.Node("menu_play_options")));
    const ui::UiNodeRect Popup = Test.Node("menu_play_options_popup");
    Test.Click(Popup.MinPixels + core::Vec2{40.0f, 1.0f + 4.0f + 31.0f + 7.0f + 12.0f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Engine.GetPlaySpeed() > 1.0);
}

TEST_CASE("plana::editor panels are in the picture an agent takes", "[editor][shell][agent]") {
    const test::ScopedTemporaryDirectory Captures("plana_editor_agent_capture");
    ShellTestEditor Test({}, core::DefaultFixedTickHz, Captures.Path.string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the agent's Editor capture test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto Capture = [&](const std::string& Name) {
        REQUIRE(Test.Commands.Invoke(
            "render_capture",
            core::Json{{"path", "capture/" + Name}},
            agent::EditSource::Agent("test")
        ));
        return test::ValueOf(render::LoadPng(Captures.Path / Name));
    };
    const render::ImageRgba8 Before = Capture("before.png");
    CHECK(Before.Width == Test.Engine.TryGetRenderer()->GetTargetWidth());
    test::SaveTestImage("editor_agent_capture", Before);

    // Another tab in the lower panel changes the picture there and leaves the toolbar as it was.
    const ui::UiNodeRect Tab = Test.Node("tab_output_log");
    Test.Click(ShellTestEditor::Center(Tab));
    const render::ImageRgba8 After = Capture("after.png");
    const auto DiffersIn = [&](core::Vec2 Min, core::Vec2 Max) {
        for (u32 Y = static_cast<u32>(Min.y); Y < static_cast<u32>(Max.y); ++Y) {
            for (u32 X = static_cast<u32>(Min.x); X < static_cast<u32>(Max.x); ++X) {
                const usize Pixel = ((static_cast<usize>(Y) * Before.Width) + X) * 4u;
                if (Before.Pixels[Pixel] != After.Pixels[Pixel]) {
                    return true;
                }
            }
        }
        return false;
    };
    CHECK(DiffersIn(Tab.MinPixels, Tab.MinPixels + Tab.SizePixels));
    CHECK_FALSE(DiffersIn({0.0f, 0.0f}, {600.0f, 24.0f}));
}

TEST_CASE("plana::editor toolbar captures the viewport and records it until the second click", "[editor][shell]") {
    const test::ScopedTemporaryDirectory Captures("plana_editor_captures");
    ShellTestEditor Test({}, core::DefaultFixedTickHz, Captures.Path.string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor capture test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto FindCaptures = [&](std::string_view Prefix, std::string_view Extension) {
        std::vector<std::filesystem::path> Found;
        for (const auto& Entry : std::filesystem::directory_iterator(Captures.Path)) {
            if (Entry.path().filename().string().starts_with(Prefix) && Entry.path().extension() == Extension) {
                Found.push_back(Entry.path());
            }
        }
        return Found;
    };

    Test.Click(ShellTestEditor::Center(Test.Node("toolbar_capture")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const std::vector<std::filesystem::path> Pictures = FindCaptures("screenshot_", ".png");
    REQUIRE(Pictures.size() == 1u);
    const render::ImageRgba8 Picture = test::ValueOf(render::LoadPng(Pictures.front()));
    const render::Renderer& Renderer = *Test.Engine.TryGetRenderer();
    CHECK(Picture.Width == Renderer.GetViewportWidth());
    CHECK(Picture.Height == Renderer.GetViewportHeight());
    CHECK(Picture.Width < Renderer.GetTargetWidth());

    agent::SceneRecorder& Recorder = Test.Commands.GetRecorder();
    Test.Click(ShellTestEditor::Center(Test.Node("toolbar_record")));
    CHECK(Recorder.GetPhase() == agent::SceneRecorderPhase::Recording);
    CHECK(Test.Session.GetPlayState() == editor::EditorPlayState::Editing);
    REQUIRE(Test.Engine.StepFrames(5) == 5);
    Test.Click(ShellTestEditor::Center(Test.Node("toolbar_record")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Recorder.GetPhase() != agent::SceneRecorderPhase::Recording);
    for (u32 Try = 0; Try < 200u && Recorder.GetPhase() == agent::SceneRecorderPhase::Encoding; ++Try) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    }
    const core::Json Recorded = test::ValueOf(Recorder.GetResult());
    CHECK(test::ValueOf(Recorded["frames"].AsU64()) >= 5u);
    CHECK(FindCaptures("lookdev_day_", ".png").size() == 1u);
    CHECK(FindCaptures("lookdev_day_", ".mp4").size() == (Recorded.Contains("video_path") ? 1u : 0u));
}

TEST_CASE("plana::editor shell tabs switch pages and splitters resize regions", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    Test.Click(ShellTestEditor::Center(Test.Node("tab_profiler")));
    CHECK(Test.Session.FindShellNode("page_profiler").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("page_output_log").has_value());

    Test.Session.BringContentBrowserToFront();
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Session.FindShellNode("page_content_browser").has_value());
    CHECK(Test.Session.IsContentBrowserShown());
    Test.Click(ShellTestEditor::Center(Test.Node("tab_output_log")));
    CHECK_FALSE(Test.Session.IsContentBrowserShown());
    CHECK(Test.Session.FindShellNode("output_log_rows").has_value());

    Test.Click(ShellTestEditor::Center(Test.Node("tab_env_mixer")));
    CHECK(Test.Session.FindShellNode("page_env_mixer").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("page_details").has_value());

    const f32 Height = Test.Node("page_outliner").SizePixels.y;
    const core::Vec2 Grip = ShellTestEditor::Center(Test.Node("split_outliner"));
    Test.Pointer(Grip, true, true);
    Test.Pointer(Grip + core::Vec2{0.0f, 80.0f}, true, false);
    Test.Pointer(Grip + core::Vec2{0.0f, 80.0f}, false, true);
    CHECK(Test.Node("page_outliner").SizePixels.y == Height + 80.0f);
}

TEST_CASE("plana::editor status bar follows the branch the game's content is on", "[editor][shell]") {
    const test::ScopedTemporaryDirectory Game("plana_editor_git");
    const std::filesystem::path Content = Game.Path / "content";
    std::filesystem::create_directories(Content);
    ShellTestEditor Test(Content.string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const f32 NotConnectedWidth = Test.Node("status_git").SizePixels.x;

    std::filesystem::create_directories(Game.Path / ".git");
    std::ofstream(Game.Path / ".git" / "HEAD") << "ref: refs/heads/a/branch/with/a/long/name/to/measure";
    REQUIRE(Test.Engine.StepFrames(80) == 80);
    CHECK(Test.Node("status_git").SizePixels.x > NotConnectedWidth * 2.0f);
    CHECK(Test.Session.FindShellNode("status_git_icon").has_value());
    CHECK(Test.Session.FindShellNode("status_ai_icon").has_value());
}

TEST_CASE("plana::editor bottom panel hides and the status bar buttons bring it back", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const f32 ViewHeight = Test.Node("viewport_image").SizePixels.y;
    CHECK(Test.Session.FindShellNode("page_ai_chat").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("status_ai_chat").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("bottom_hide")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("page_ai_chat").has_value());
    CHECK(Test.Node("viewport_image").SizePixels.y > ViewHeight + 200.0f);

    // The status bar shows its buttons only while the panel is hidden; one opens the panel on its page.
    Test.Click(ShellTestEditor::Center(Test.Node("status_profiler")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Session.FindShellNode("page_profiler").has_value());
    CHECK(Test.Node("viewport_image").SizePixels.y == ViewHeight);
    CHECK_FALSE(Test.Session.FindShellNode("status_profiler").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("bottom_hide")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("status_ai_chat")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Session.FindShellNode("page_ai_chat").has_value());
    for (const std::string_view Page : {"changes", "timeline"}) {
        Test.Click(ShellTestEditor::Center(Test.Node("bottom_hide")));
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        Test.Click(ShellTestEditor::Center(Test.Node(std::format("status_{}", Page))));
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        CHECK(Test.Session.FindShellNode(std::format("page_{}", Page)).has_value());
    }

    // Bringing a bottom page to the front also shows the panel.
    Test.Session.BringContentBrowserToFront();
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Test.Session.FindShellNode("page_content_browser").has_value());
}

TEST_CASE("plana::editor Outliner rows select and deselect entities", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const std::vector<world::EntityId> Entities = Test.Engine.GetWorld().GetAliveEntitiesSorted();
    REQUIRE(Entities.size() > 2u);
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());

    // Rows are 22 px tall from the list's top.
    const ui::UiNodeRect Rows = Test.Node("outliner_rows");
    const core::Vec2 SecondRow = Rows.MinPixels + core::Vec2{40.0f, 22.0f + 11.0f};
    Test.Click(SecondRow);
    CHECK(Test.Session.GetSelectedEntity() == Entities[1]);

    Test.Click(SecondRow);
    CHECK(Test.Session.GetSelectedEntity() == Entities[1]);

    platform::InputFrame ShiftClick{};
    ShiftClick.PointerPosition = Rows.MinPixels + core::Vec2{40.0f, 11.0f};
    ShiftClick.SetKeyDown(platform::KeyCode::LeftShift, true);
    for (const bool Down : {true, false}) {
        ShiftClick.SetKeyDown(platform::KeyCode::MouseLeft, Down);
        platform::InputFrame Frame = ShiftClick;
        Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
        Test.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    }
    CHECK(Test.Session.GetSelectedEntities().size() == 2u);
    CHECK(Test.Session.GetSelectedEntity() == Entities.front());

    Test.Click(ShellTestEditor::Center(Test.Node("deselect")));
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());
}

TEST_CASE("plana::editor Outliner and Details search fields filter their rows", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId FirstLamp = World.Spawn("lamp_a");
    REQUIRE(World.Spawn("crate").IsValid());
    const world::EntityId Lamp = World.Spawn("lamp_b");
    World.AddOrReplace<world::VisibilityComponent>(Lamp, world::VisibilityComponent{});
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Session.SelectEntity({});

    // Rows are 22 px tall: typing "lamp" (any case) leaves lamp_a and lamp_b, without crate between them.
    Test.Click(ShellTestEditor::Center(Test.Node("outliner_search")));
    Test.Engine.GetPlatform().InjectTextInput("LAMP");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Rows = Test.Node("outliner_rows");
    Test.Click(Rows.MinPixels + core::Vec2{40.0f, 11.0f});
    CHECK(Test.Session.GetSelectedEntity() == FirstLamp);
    Test.Click(Rows.MinPixels + core::Vec2{40.0f, 22.0f + 11.0f});
    CHECK(Test.Session.GetSelectedEntity() == Lamp);

    // Details keeps the sections whose names match: "visib" leaves the Visibility header and its field first.
    Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
    Test.Engine.GetPlatform().InjectTextInput("visib");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Fields = Test.Node("inspector_rows");
    // Rows are 24 px tall; the enum row's dropdown opens its options (Inherited, Visible, Hidden) under it, 22 px each.
    const f32 ValueX = Fields.MinPixels.x + Fields.SizePixels.x - 40.0f;
    Test.Click(core::Vec2{ValueX, Fields.MinPixels.y + 24.0f + 12.0f});
    Test.Click(core::Vec2{ValueX, Fields.MinPixels.y + 24.0f + 12.0f + 10.0f + 3.0f + (22.0f * 2.0f) + 11.0f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.Get<world::VisibilityComponent>(Lamp).Value == world::Visibility::Hidden);
}

TEST_CASE("plana::editor Outliner lists children under their parent and shows a new selection", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId House = World.Spawn("house");
    const world::EntityId Tree = World.Spawn("tree");
    const world::EntityId Door = World.Spawn("door");
    const world::EntityId Handle = World.Spawn("handle");
    World.AddOrReplace<world::ChildOfComponent>(Door, world::ChildOfComponent{.Parent = World.MakeRef(House)});
    World.AddOrReplace<world::ChildOfComponent>(Handle, world::ChildOfComponent{.Parent = World.MakeRef(Door)});
    for (u32 Index = 0; Index < 60u; ++Index) {
        REQUIRE(World.Spawn(std::format("fence_{}", Index)).IsValid());
    }
    const world::EntityId Last = World.Spawn("last");
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // Rows are 22 px tall; a row's arrow is the 18 px button at its left end.
    const ui::UiNodeRect Rows = Test.Node("outliner_rows");
    const auto ClickRow = [&](u32 Row, f32 X) {
        Test.Click(Rows.MinPixels + core::Vec2{X, (22.0f * static_cast<f32>(Row)) + 11.0f});
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    };
    ClickRow(1u, 60.0f);
    CHECK(Test.Session.GetSelectedEntity() == Tree);
    ClickRow(0u, 9.0f);
    CHECK(Test.Session.GetSelectedEntity() == Tree);
    ClickRow(1u, 60.0f);
    CHECK(Test.Session.GetSelectedEntity() == Door);
    ClickRow(0u, 9.0f);
    ClickRow(1u, 60.0f);
    CHECK(Test.Session.GetSelectedEntity() == Tree);

    // Selected elsewhere, an entity opens the ones above it: house, door, handle.
    Test.Session.SelectEntity(Handle);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    ClickRow(1u, 60.0f);
    CHECK(Test.Session.GetSelectedEntity() == Door);
    ClickRow(2u, 80.0f);
    CHECK(Test.Session.GetSelectedEntity() == Handle);

    // One far down the list scrolls into view, to the bottom row.
    Test.Session.SelectEntity(Last);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.CtrlClick(Rows.MinPixels + core::Vec2{60.0f, Rows.SizePixels.y - 11.0f});
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());
}

TEST_CASE("plana::editor Outliner eye hides an entity and shows it again", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Lamp = World.Spawn("lamp");
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Session.SelectEntity({});

    // The eye is the 26 px button at the right end of the 22 px row; it does not select the row.
    const ui::UiNodeRect Rows = Test.Node("outliner_rows");
    const core::Vec2 Eye{Rows.MinPixels.x + Rows.SizePixels.x - 13.0f, Rows.MinPixels.y + 11.0f};
    Test.Click(Eye);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    REQUIRE(World.Has<world::VisibilityComponent>(Lamp));
    CHECK(World.Get<world::VisibilityComponent>(Lamp).Value == world::Visibility::Hidden);
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());

    Test.Click(Eye);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.Get<world::VisibilityComponent>(Lamp).Value == world::Visibility::Inherited);
}

TEST_CASE("plana::editor Output Log lists new log lines and Clear empties it", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_output_log")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("output_log_clear")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("log_line").has_value());

    PLANA_LOG_WARN("output log probe line");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Node("log_line").MinPixels.y == Test.Node("output_log_rows").MinPixels.y);

    Test.Click(ShellTestEditor::Center(Test.Node("output_log_clear")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("log_line").has_value());
}

TEST_CASE("plana::editor Output Log finds lines by their words", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_output_log")));
    PLANA_LOG_WARN("the probe crate fell over");
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    Test.Click(ShellTestEditor::Center(Test.Node("output_log_search")));
    Test.Engine.GetPlatform().InjectTextInput("crate probe");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Session.FindShellNode("log_line").has_value());
    Test.Engine.GetPlatform().InjectTextInput(" nothing");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("log_line").has_value());
}

TEST_CASE("plana::editor Output Log shows a picked line in full", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_output_log")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("output_log_clear")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("output_log_detail").has_value());

    PLANA_LOG_WARN("a long line\nof three\nlines");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("log_line")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Node("output_log_detail_text").SizePixels.y > 2.0f * Test.Node("log_line").SizePixels.y);
    Test.Click(ShellTestEditor::Center(Test.Node("log_line")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("output_log_detail").has_value());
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
    REQUIRE(World.IsAlive(Old));
    World.Despawn(Old);
    const auto Replacement = World.Spawn("second");
    REQUIRE(Replacement.Index == Old.Index);
    REQUIRE(Replacement.Generation != Old.Generation);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(Test.Node("outliner_rows").MinPixels + core::Vec2{40.0f, 33.0f});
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
    const u32 HeaderRow = test::FindDetailsHeaderRow(World, Probe, world::VisibilityComponent::DescribeType().Name);
    // Rows are 24 px tall. The enum row's dropdown fills its right part, 20 px tall in the middle of the row; its
    // options open under it, 22 px each, after the popup's 1 px border and 2 px padding.
    const ui::UiNodeRect List = Test.Node("inspector_rows");
    const auto RowY = [&List](u32 Index) {
        return List.MinPixels.y + (24.0f * static_cast<f32>(Index)) + 12.0f;
    };
    const f32 ValueX = List.MinPixels.x + List.SizePixels.x - 40.0f;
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

TEST_CASE("plana::editor Details edits every selected entity as one undo step", "[editor][shell][undo]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    const auto Spawn = [&Test](std::string_view Name, f64 X) {
        const core::Json Params{
            {"name", Name},
            {"components", core::Json{{"Transform", core::Json{{"position", core::Json{X, X, X}}}}}}
        };
        const core::Result<core::Json> Spawned =
            Test.Commands.Invoke("entity_spawn", Params, agent::EditSource::Human());
        REQUIRE(Spawned.has_value());
        return Test.Engine.GetWorld().FindEntityByName(Name);
    };
    const world::EntityId First = Spawn("edit_a", 1.0);
    const world::EntityId Second = Spawn("edit_b", 2.0);
    const world::World& World = Test.Engine.GetWorld();
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    // The Outliner search leaves the two rows, 22 px tall.
    Test.Click(ShellTestEditor::Center(Test.Node("outliner_search")));
    Test.Engine.GetPlatform().InjectTextInput("edit_");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const core::Vec2 Rows = Test.Node("outliner_rows").MinPixels;
    Test.Click(Rows + core::Vec2{40.0f, 11.0f});
    Test.CtrlClick(Rows + core::Vec2{40.0f, 33.0f});
    REQUIRE(Test.Session.GetSelectedEntities().size() == 2u);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // Transform comes first: a header, then the position, whose X, Y and Z share the right 56% of the row.
    const ui::UiNodeRect Details = Test.Node("inspector_rows");
    const usize StepsBefore = Test.Commands.GetUndoStack().GetSteps().size();
    Test.Click(Details.MinPixels + core::Vec2{Details.SizePixels.x * 0.55f, 24.0f + 12.0f});
    test::EraseText(Test.Engine.GetPlatform(), "1.000000");
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Engine.GetPlatform().InjectTextInput("7");
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Engine.GetPlatform().InjectTextEditKey(platform::KeyCode::Tab);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const auto PositionOf = [&World](world::EntityId Entity) {
        const core::WorldPosition64& At = World.Get<world::TransformComponent>(Entity).Position;
        return std::array{At.X, At.Y, At.Z};
    };
    CHECK(PositionOf(First) == std::array{7.0, 1.0, 1.0});
    CHECK(PositionOf(Second) == std::array{7.0, 2.0, 2.0});
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == StepsBefore + 1u);

    // Tab left the caret in Y; a click that selects nothing still gives the value to both.
    Test.Engine.GetPlatform().InjectTextInput("5");
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("deselect")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(PositionOf(First) == std::array{7.0, 5.0, 1.0});
    CHECK(PositionOf(Second) == std::array{7.0, 5.0, 2.0});
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());

    for (const std::array Expected : {std::array{7.0, 2.0, 2.0}, std::array{2.0, 2.0, 2.0}}) {
        REQUIRE(Test.Commands.Invoke("edit_undo", core::Json::MakeObject(), agent::EditSource::Human()).has_value());
        CHECK(PositionOf(Second) == Expected);
    }
    CHECK(PositionOf(First) == std::array{1.0, 1.0, 1.0});
}

TEST_CASE("plana::editor an optional field's tick sets it on every selected entity", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const auto Spawn = [&World](std::string_view Name, std::optional<f32> Saturation) {
        const world::EntityId Volume = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Volume);
        World.AddOrReplace<render_extract::PostProcessVolumeComponent>(Volume).ColorGrading.Saturation = Saturation;
        return Volume;
    };
    const world::EntityId First = Spawn("volume_a", 0.5f);
    const world::EntityId Second = Spawn("volume_b", std::nullopt);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("outliner_search")));
    Test.Engine.GetPlatform().InjectTextInput("volume_");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const core::Vec2 Rows = Test.Node("outliner_rows").MinPixels;
    Test.Click(Rows + core::Vec2{40.0f, 11.0f});
    Test.CtrlClick(Rows + core::Vec2{40.0f, 33.0f});
    REQUIRE(Test.Session.GetSelectedEntities().size() == 2u);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
    Test.Engine.GetPlatform().InjectTextInput("saturation");
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // The component header, the ColorGrading group, then the field: its tick starts the label.
    const core::Vec2 Tick = Test.Node("inspector_rows").MinPixels + core::Vec2{33.0f, (24.0f * 2.0f) + 12.0f};
    const auto SaturationOf = [&World](world::EntityId Volume) {
        return World.Get<render_extract::PostProcessVolumeComponent>(Volume).ColorGrading.Saturation;
    };
    Test.Click(Tick);
    CHECK(SaturationOf(First) == 0.5f);
    CHECK(SaturationOf(Second) == 1.0f);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(Tick);
    CHECK_FALSE(SaturationOf(First).has_value());
    CHECK_FALSE(SaturationOf(Second).has_value());
}

TEST_CASE("plana::editor Details lists only the fields a save keeps", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Box = World.Spawn("box");
    World.AddOrReplace<world::TransformComponent>(Box);
    // Whether a new Editor session's Details search finds anything: a match keeps at least its component's header.
    const auto Finds = [&](std::string_view Search) {
        REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
        Test.Session.SelectEntity(Box);
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
        Test.Engine.GetPlatform().InjectTextInput(Search);
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        const bool Found = Test.Session.FindShellNode("arrow").has_value();
        Test.Session.Shutdown();
        return Found;
    };
    CHECK(Finds("Position"));
    CHECK_FALSE(Finds("TeleportSerial"));
    CHECK_FALSE(Finds("GlobalTransform"));
    CHECK(World.Has<world::GlobalTransformComponent>(Box));
}

TEST_CASE("plana::editor Details names read as words and are found with or without the spaces", "[editor][shell]") {
    CHECK(editor::SpaceWords("SkyYawDeg") == "Sky Yaw Deg");
    CHECK(editor::SpaceWords("UIScale") == "UI Scale");
    CHECK(editor::SpaceWords("Ev100") == "Ev100");
    CHECK(editor::SpaceWords("") == "");
    const auto Shown = [](std::string_view Name) {
        const editor::NameAndUnit Split = editor::SplitUnit(Name);
        return std::format("{}|{}", Split.Name, Split.Unit);
    };
    CHECK(Shown("BaseHeightM") == "Base Height|m");
    CHECK(Shown("DensityPerM") == "Density|1/m");
    CHECK(Shown("TurnSpeedDegPerSec") == "Turn Speed|°/s");
    CHECK(Shown("ShutterFraction") == "Shutter Fraction|");
    CHECK(Shown("Deg") == "Deg|");
    CHECK(Shown("PerSec") == "Per|s");

    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Sun = World.Spawn("sun");
    World.AddOrReplace<world::TransformComponent>(Sun);
    World.AddOrReplace<world::DirectionalLightComponent>(Sun);
    for (const std::string_view Search :
         {"IlluminanceLux", "Illuminance Lux", "DirectionalLight", "Directional Light"}) {
        INFO(Search);
        REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
        Test.Session.SelectEntity(Sun);
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
        Test.Engine.GetPlatform().InjectTextInput(Search);
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        CHECK(Test.Session.FindShellNode("arrow").has_value());
        Test.Session.Shutdown();
    }
}

TEST_CASE("plana::editor a slider drag is one undo step and keeps agents off the entity", "[editor][shell][undo]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Probe = World.Spawn("drag_probe");
    World.AddOrReplace<world::TransformComponent>(Probe);
    World.AddOrReplace<world::CameraComponent>(Probe);
    const f32 Start = World.AddOrReplace<world::ExposureComponent>(Probe).Ev100;
    Test.Session.SelectEntity(Probe);
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const u32 ExposureRow =
        1u + test::FindDetailsHeaderRow(World, Probe, world::ExposureComponent::DescribeType().Name);
    // Make the Details list taller so the Exposure row is on screen at this window size.
    const core::Vec2 Grip = ShellTestEditor::Center(Test.Node("split_outliner"));
    Test.Pointer(Grip, true, true);
    Test.Pointer(Grip - core::Vec2{0.0f, 80.0f}, true, false);
    Test.Pointer(Grip - core::Vec2{0.0f, 80.0f}, false, true);
    REQUIRE(Test.Engine.StepFrames(1) == 1);

    // The slider lies between the label (44% of the row) and the number field at its right end.
    const ui::UiNodeRect List = Test.Node("inspector_rows");
    const auto OnSlider = [&](f32 Part) {
        return List.MinPixels + core::Vec2{List.SizePixels.x * Part, (24.0f * static_cast<f32>(ExposureRow)) + 12.0f};
    };
    const auto Ev100 = [&] {
        return World.Get<world::ExposureComponent>(Probe).Ev100;
    };
    const agent::EditSource Agent = agent::EditSource::Agent("test");
    const core::Json Rename{{"uuid", World.GetUuid(Probe).ToString()}, {"set_name", "taken"}};

    Test.Pointer(OnSlider(0.5f), true, true);
    const f32 Pressed = Ev100();
    Test.Pointer(OnSlider(0.6f), true, false);
    const f32 Dragged = Ev100();
    CHECK(Pressed != Start);
    CHECK(Dragged > Pressed);
    CHECK_FALSE(Test.Commands.Invoke("entity_patch", Rename, Agent).has_value());
    Test.Pointer(OnSlider(0.6f), false, true);
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == 1u);

    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Ev100() == Start);
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyY, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Ev100() == Dragged);
    CHECK(Test.Commands.Invoke("entity_patch", Rename, Agent).has_value());
}

TEST_CASE("plana::editor Env. Mixer edits the scene look without a selection", "[editor][shell][undo]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Sky = World.Spawn("sky");
    const f32 Start = World.AddOrReplace<world::EnvironmentComponent>(Sky).SkyYawDeg.Value;
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Session.SelectEntity({});
    Test.Click(ShellTestEditor::Center(Test.Node("tab_env_mixer")));
    Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
    Test.Engine.GetPlatform().InjectTextInput("Sky Yaw");
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // Only the Sky section is left: its header, then the slider, whose left end is at 44% of the row. Rows are 24 px
    // tall.
    const ui::UiNodeRect List = Test.Node("env_mixer_rows");
    Test.Click(List.MinPixels + core::Vec2{List.SizePixels.x * 0.5f, 24.0f + 12.0f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const auto SkyYawDeg = [&] {
        return World.Get<world::EnvironmentComponent>(Sky).SkyYawDeg.Value;
    };
    CHECK(SkyYawDeg() < Start);
    // The slider spans the usual values, not every valid one.
    CHECK(SkyYawDeg() >= -180.0f);
    CHECK_FALSE(Test.Session.GetSelectedEntity().IsValid());

    // The edit is the same undoable step as one made in Details.
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == 1u);
    REQUIRE(Test.Commands.Invoke("edit_undo", core::Json::MakeObject(), agent::EditSource::Human()).has_value());
    CHECK(SkyYawDeg() == Start);
}

TEST_CASE("plana::editor Env. Mixer adds a missing look component to the entity it belongs to", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Sky = World.Spawn("sky");
    World.AddOrReplace<world::EnvironmentComponent>(Sky);
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_env_mixer")));
    Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
    Test.Engine.GetPlatform().InjectTextInput("Add Fog");
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // The Sky header and the button under it are left. Rows are 24 px tall.
    const ui::UiNodeRect List = Test.Node("env_mixer_rows");
    Test.Click(List.MinPixels + core::Vec2{60.0f, 36.0f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(World.Has<render_extract::FogComponent>(Sky));
}

TEST_CASE("plana::editor Env. Mixer opens a group of fields with its row", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Sky = World.Spawn("sky");
    World.AddOrReplace<world::EnvironmentComponent>(Sky);
    const f32 Start = World.AddOrReplace<render_extract::ToonComponent>(Sky).RampDefault.ShadowThresholdRatio;
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_env_mixer")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);

    // Rows are 24 px tall. With the Sky section closed they are Sky, the Add Physical Sky and Add Fog
    // buttons, Toon Shading, then one closed row per group, RampDefault first.
    const ui::UiNodeRect List = Test.Node("env_mixer_rows");
    const auto OnRow = [&](f32 Row, f32 Part) {
        return List.MinPixels + core::Vec2{List.SizePixels.x * Part, (24.0f * Row) + 12.0f};
    };
    const auto ShadowThresholdRatio = [&] {
        return World.Get<render_extract::ToonComponent>(Sky).RampDefault.ShadowThresholdRatio;
    };
    Test.Click(OnRow(0.0f, 0.2f));
    Test.Click(OnRow(4.0f, 0.2f));
    // The slider under it starts right after the label (44% of the row).
    Test.Click(OnRow(5.0f, 0.48f));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const f32 Edited = ShadowThresholdRatio();
    CHECK(Edited != Start);
    render::ImageRgba8 Image{};
    REQUIRE(Test.Engine.RenderAndCaptureOffscreen(Image, true));
    test::SaveTestImage("editor_env_mixer_group", Image);

    // Closed again, the same place holds the next group's row.
    Test.Click(OnRow(4.0f, 0.2f));
    Test.Click(OnRow(5.0f, 0.7f));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(ShadowThresholdRatio() == Edited);
}

TEST_CASE("plana::editor Project Settings lists the tunings, Env. Mixer does not", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    const auto& Tuning = Test.Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>();
    const bool Start = Tuning.AutoExposureEnabled;
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.OpenProjectSettings();
    const auto Capture = [&Test](std::string_view Name) {
        render::ImageRgba8 Image{};
        REQUIRE(Test.Engine.RenderAndCaptureOffscreen(Image, true));
        test::SaveTestImage(Name, Image);
    };
    Capture("editor_project_settings");
    Test.PickProjectCategory(1);
    Capture("editor_project_settings_input");
    // The search looks in every category, Rendering included, and leaves the render section's header, then the field.
    // Rows are 24 px tall, and the check box starts right after the label (44% of the row).
    Test.SearchProjectSettings("AutoExposureEnabled");
    Capture("editor_project_settings_search");
    const auto ClickField = [&Test](std::string_view Rows) {
        const ui::UiNodeRect List = Test.Node(Rows);
        Test.Click(List.MinPixels + core::Vec2{(List.SizePixels.x * 0.44f) + 12.0f, 24.0f + 12.0f});
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    };
    ClickField("project_settings_rows");
    CHECK(Tuning.AutoExposureEnabled != Start);
    // Picking Input narrows the search to it, which leaves no row to click.
    Test.PickProjectCategory(1);
    ClickField("project_settings_rows");
    CHECK(Tuning.AutoExposureEnabled != Start);
    Test.Click(ShellTestEditor::Center(Test.Node("project_settings_close")));
    CHECK_FALSE(Test.Session.IsProjectSettingsOpen());

    Test.Click(ShellTestEditor::Center(Test.Node("tab_env_mixer")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
    Test.Engine.GetPlatform().InjectTextInput("AutoExposureEnabled");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    ClickField("env_mixer_rows");
    CHECK(Tuning.AutoExposureEnabled != Start);
}

TEST_CASE("plana::editor input key lists read and write as words", "[editor]") {
    const platform::InputKeyList Keys{
        {platform::KeyCode::KeyW, platform::KeyCode::Digit1, platform::KeyCode::LeftShift, platform::KeyCode::F10}
    };
    CHECK(editor::KeyListText(Keys) == "W, 1, Left Shift, F10");
    CHECK(
        editor::ReadKeyListText("w, 1,left shift , F10,") ==
        core::Json::MakeArray({"KeyW", "Digit1", "LeftShift", "F10"})
    );
    CHECK(editor::ReadKeyListText("GamepadSouth, Jmp") == core::Json::MakeArray({"GamepadSouth", "Jmp"}));
    CHECK(editor::ReadKeyListText("") == core::Json::MakeArray());
    // Every key's text names that key and no other.
    for (const platform::KeyCode Key : core::EnumValues<platform::KeyCode>) {
        CHECK(editor::ReadKeyListText(editor::KeyText(Key)) == core::Json::MakeArray({core::EnumName(Key)}));
    }

    const core::Json Live{{"xbox", core::Json::MakeArray({core::Json{{"key", "F1"}}, core::Json{{"key", "F2"}}})}};
    const core::Json Patch = editor::MakeTuningPatch(Live, {"xbox", "1", "key"}, core::Json("F3"));
    CHECK(Patch == core::Json{{"xbox", core::Json::MakeArray({core::Json{{"key", "F1"}}, core::Json{{"key", "F3"}}})}});
}

TEST_CASE("plana::editor a number typed for one axis leaves the others alone", "[editor]") {
    const core::Json Before{1.0, 2.0, 3.0};
    CHECK(
        editor::KeepOtherNumbers(Before, core::Json{1.0, 5.0, 3.0}) == core::Json::MakeArray({nullptr, 5.0, nullptr})
    );
}

TEST_CASE("plana::editor input key edits replace one device's keys", "[editor]") {
    using platform::InputDeviceKind;
    const core::Json Jump = core::Json::MakeArray({"Space", "GamepadSouth", "KeyJ"});
    CHECK(
        editor::ReplaceDeviceKeys(Jump, InputDeviceKind::KeyboardMouse, "Enter") ==
        core::Json::MakeArray({"Enter", "GamepadSouth"})
    );
    CHECK(editor::ReplaceDeviceKeys(Jump, InputDeviceKind::Gamepad, "") == core::Json::MakeArray({"Space", "KeyJ"}));
    // The same keys again keep the list, its order included.
    CHECK(editor::ReplaceDeviceKeys(Jump, InputDeviceKind::KeyboardMouse, "Space, J") == Jump);
    CHECK(
        editor::ReplaceDeviceKeys(Jump, InputDeviceKind::KeyboardMouse, "Space, Gamepad South, Gamepad East") ==
        core::Json::MakeArray({"Space", "GamepadSouth", "GamepadEast"})
    );
}

TEST_CASE("plana::editor Project Settings adds a pressed key to an action", "[editor][shell][undo]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    const auto& Bindings = Test.Engine.GetWorld().GetTuning<platform::InputBindingsParams>();
    const auto FlyUpKeys = [&Bindings] {
        return Bindings.Contexts.at(platform::FreeCameraInputContext).Actions.at("fly_up"_id).Keys;
    };
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.OpenProjectSettings();
    Test.SearchProjectSettings("fly_up");

    // The section's header, the context's group, the devices' names, then the action; its add button is at the row's
    // right end.
    const ui::UiNodeRect List = Test.Node("project_settings_rows");
    const core::Vec2 AddButton = List.MinPixels + core::Vec2{List.SizePixels.x - 24.0f, (24.0f * 3.0f) + 12.0f};
    const std::vector<platform::KeyCode> Start = FlyUpKeys();
    Test.Click(AddButton);
    // Escape stops the wait only; the window stays.
    Test.Press(platform::KeyCode::Escape);
    CHECK(Test.Session.IsProjectSettingsOpen());
    CHECK(FlyUpKeys() == Start);
    Test.Click(AddButton);
    Test.Press(platform::KeyCode::KeyT);
    std::vector<platform::KeyCode> Added = Start;
    Added.push_back(platform::KeyCode::KeyT);
    CHECK(FlyUpKeys() == Added);
    // The row waits for one key only, and the other actions keep theirs.
    Test.Press(platform::KeyCode::KeyY);
    CHECK(FlyUpKeys() == Added);
    CHECK(Bindings.Contexts.at(platform::FreeCameraInputContext).Actions.contains("fly_down"_id));

    // The gamepad's field is left of the add button, and leaves the keyboard's keys alone.
    Test.Click(AddButton - core::Vec2{60.0f, 0.0f});
    Test.Engine.GetPlatform().InjectTextInput("Gamepad South");
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    // Leaving the field applies its text.
    Test.Click(ShellTestEditor::Center(Test.Node("project_settings_title_row")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Added.push_back(platform::KeyCode::GamepadSouth);
    CHECK(FlyUpKeys() == Added);
    render::ImageRgba8 Image{};
    REQUIRE(Test.Engine.RenderAndCaptureOffscreen(Image, true));
    test::SaveTestImage("editor_input_keys", Image);
}

TEST_CASE("plana::editor Project Settings picks a color inside its window", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.GetWorld().RegisterTuning<ColorProbeParams>();
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.OpenProjectSettings();
    Test.SearchProjectSettings("tint");
    const ui::UiNodeRect List = Test.Node("project_settings_rows");
    Test.Click(List.MinPixels + core::Vec2{(List.SizePixels.x * 0.44f) + 12.0f, 24.0f + 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Window = Test.Node("project_settings_window");
    const ui::UiNodeRect Square = Test.Node("value_square");
    CHECK(Square.MinPixels.x > Window.MinPixels.x);
    CHECK(Square.MinPixels.y > List.MinPixels.y + 48.0f);
    CHECK(Square.MinPixels.y + Square.SizePixels.y < Window.MinPixels.y + Window.SizePixels.y);

    const auto& Probe = Test.Engine.GetWorld().GetTuning<ColorProbeParams>();
    const core::Vec3 Start = Probe.Tint;
    Test.Click(Square.MinPixels + core::Vec2{4.0f, 4.0f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Probe.Tint != Start);
    // A click that closes a menu is not one on the color under it.
    const core::Vec3 Picked = Probe.Tint;
    Test.Click(ShellTestEditor::Center(Test.Node("menu_file")));
    Test.Click(Square.MinPixels + (Square.SizePixels * 0.8f));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(Probe.Tint == Picked);
    render::ImageRgba8 Image{};
    REQUIRE(Test.Engine.RenderAndCaptureOffscreen(Image, true));
    test::SaveTestImage("editor_project_settings_color", Image);
}

TEST_CASE("plana::editor Profiler graph bars pick a frame to break down", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(4) == 4);
    Test.Click(ShellTestEditor::Center(Test.Node("tab_profiler")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("report_button").has_value());

    const ui::UiNodeRect Graph = Test.Node("frame_graph");
    Test.Click(Graph.MinPixels + core::Vec2{3.0f, Graph.SizePixels.y * 0.5f});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    REQUIRE(Test.Session.FindShellNode("report_button").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("tab_output_log")));
    CHECK_FALSE(Test.Session.FindShellNode("frame_graph").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("tab_profiler")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Click(ShellTestEditor::Center(Test.Node("report_button")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("report_button").has_value());
}

TEST_CASE("plana::editor Content Browser tile dragged onto the viewport spawns its prefab", "[editor][shell]") {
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

TEST_CASE("plana::editor a prefab dropped on a surface without a collider lands on it", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    Test.Session.BringContentBrowserToFront();
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("content_engine")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    world::World& World = Test.Engine.GetWorld();
    const render::CameraData Camera = Test.Engine.TryGetRenderer()->GetRenderCamera();
    const world::EntityId Block = World.Spawn("block");
    World.AddOrReplace<world::TransformComponent>(
        Block,
        world::TransformComponent{
            .Position = Camera.WorldOrigin.Translated(core::DVec3{glm::normalize(Camera.Forward)} * 5.0),
            .Scale = core::Vec3{2.0f, 2.0f, 2.0f},
        }
    );
    World.AddOrReplace<world::MeshComponent>(
        Block,
        world::MeshComponent{.MeshAssetPath = core::MeshPath(core::PathText{asset::BuiltinBoxMeshPath})}
    );
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    const std::vector<world::EntityId> Before = World.GetAliveEntitiesSorted();
    const core::Vec2 Tile = ShellTestEditor::Center(Test.Node("tile"));
    const core::Vec2 View = ShellTestEditor::Center(Test.Node("viewport_image"));
    Test.Pointer(Tile, true, true);
    Test.Pointer(Tile + core::Vec2{20.0f, 0.0f}, true, false);
    Test.Pointer(View, true, false);
    Test.Pointer(View, false, true);
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const std::vector<world::EntityId> After = World.GetAliveEntitiesSorted();
    const auto Dropped = std::ranges::find_if(After, [&](world::EntityId Entity) {
        return !std::ranges::contains(Before, Entity) && !World.Has<world::ChildOfComponent>(Entity);
    });
    REQUIRE(Dropped != After.end());
    const core::WorldPosition64 At = World.Get<world::GlobalTransformComponent>(*Dropped).Position;
    const core::DVec3 FromMiddle = glm::abs(At.OffsetFrom(World.Get<world::TransformComponent>(Block).Position));
    CHECK(std::max({FromMiddle.x, FromMiddle.y, FromMiddle.z}) == Catch::Approx(1.0).margin(0.001));
    // Short enough to read whole in Details and in the scene file.
    CHECK(core::ToCompactJsonText(core::Json(At.X)).size() <= 9u);
}

TEST_CASE("plana::editor Load Scene dialog picks a scene by its tile or path", "[editor][shell]") {
    const test::ScopedTemporaryDirectory GameRoot("plana_editor_load_scene");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::filesystem::create_directories(GameRoot.Path / "levels");
    const std::string EmptyScene = core::ToCanonicalJsonText({
        {"schema_version", 5},
        {"entities", core::Json::MakeArray()},
    });
    for (const std::string_view Name : {"a", "b", "c", "d", "e"}) {
        std::ofstream(GameRoot.Path / "scenes" / std::format("yard_{}.scene.json", Name)) << EmptyScene;
    }
    std::ofstream(GameRoot.Path / "levels" / "unlisted.scene.json") << EmptyScene;

    ShellTestEditor Test(GameRoot.Path.string(), core::DefaultFixedTickHz, (GameRoot.Path / "captures").string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(
        Test.Commands,
        editor::EditorConfig{.StartPaused = true, .EditorExecutablePath = PLANA_TEST_CLI_PATH}
    ));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const std::string OpenAtStart = Test.Engine.GetLoadedScenePath();

    const auto OpenAndSearch = [&Test](std::string_view Text) {
        // "Load Scene..." is the first File menu item: a 24 px row under a 7 px separator slot, below the popup's
        // 1 px border and 4 px padding.
        Test.Click(ShellTestEditor::Center(Test.Node("menu_file")));
        Test.Click(Test.Node("menu_file_popup").MinPixels + core::Vec2{40.0f, 1.0f + 4.0f + 7.0f + 12.0f});
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        REQUIRE(Test.Session.FindShellNode("dialog_tiles").has_value());
        Test.Engine.GetPlatform().InjectTextInput(std::string(Text));
        REQUIRE(Test.Engine.StepFrames(2) == 2);
    };
    const auto FindTile = [&Test](usize Column) {
        // Tiles are 208 px wide and 8 px apart, under a 24 px heading.
        return Test.Node("dialog_tiles").MinPixels + core::Vec2{(216.0f * static_cast<f32>(Column)) + 100.0f, 120.0f};
    };
    const auto IsOpen = [&Test] {
        return Test.Session.FindShellNode("dialog_box").has_value();
    };

    OpenAndSearch("no such scene");
    Test.Click(ShellTestEditor::Center(Test.Node("dialog_confirm")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(IsOpen());
    Test.Press(platform::KeyCode::Escape);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(IsOpen());
    CHECK(Test.Engine.GetLoadedScenePath() == OpenAtStart);

    // A click only picks; four tiles stand in a row, so Down from the second one ends on the fifth.
    OpenAndSearch("game://scenes/yard");
    Test.Click(FindTile(1));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(IsOpen());
    Test.Press(platform::KeyCode::Down);
    Test.Click(ShellTestEditor::Center(Test.Node("dialog_confirm")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(IsOpen());
    CHECK(Test.Engine.GetLoadedScenePath() == "game://scenes/yard_e.scene.json");

    OpenAndSearch("game://scenes/yard");
    Test.Click(FindTile(2));
    Test.Click(FindTile(2));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(IsOpen());
    CHECK(Test.Engine.GetLoadedScenePath() == "game://scenes/yard_c.scene.json");

    OpenAndSearch("game://levels/unlisted.scene.json");
    Test.Click(ShellTestEditor::Center(Test.Node("dialog_confirm")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(IsOpen());
    CHECK(Test.Engine.GetLoadedScenePath() == "game://levels/unlisted.scene.json");
}

TEST_CASE("plana::editor Load Scene dialog shows a rendered picture of the scene", "[editor][shell]") {
    const test::ScopedTemporaryDirectory GameRoot("plana_editor_scene_picture");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::filesystem::copy_file(
        test::GetContentDirectory() / "scenes" / "default_sandbox.scene.json",
        GameRoot.Path / "scenes" / "yard.scene.json"
    );
    ShellTestEditor Test(GameRoot.Path.string(), core::DefaultFixedTickHz, (GameRoot.Path / "captures").string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(
        Test.Commands,
        editor::EditorConfig{.StartPaused = true, .EditorExecutablePath = PLANA_TEST_CLI_PATH}
    ));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("menu_file")));
    Test.Click(Test.Node("menu_file_popup").MinPixels + core::Vec2{40.0f, 1.0f + 4.0f + 7.0f + 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    // This game's only scene is the first tile, so its picture is the first one rendered. Looked at beside the mark in
    // the picture's middle.
    const core::Vec2 Corner = Test.Node("dialog_tiles").MinPixels + core::Vec2{20.0f, 50.0f};
    const auto X = static_cast<u32>(Corner.x);
    const auto Y = static_cast<u32>(Corner.y);
    render::ImageRgba8 Capture{};
    const auto ReadCorner = [&] {
        REQUIRE(Test.Engine.RenderAndCaptureOffscreen(Capture, true));
        return test::MeanLuma(Capture, X, Y, X + 40u, Y + 30u);
    };
    const f64 WithoutPicture = ReadCorner();
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
    while (ReadCorner() == WithoutPicture && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        REQUIRE(Test.Engine.StepFrames(1) == 1);
    }
    CHECK(ReadCorner() != WithoutPicture);
    const std::filesystem::path Pictures = GameRoot.Path / "captures" / "thumbnails";
    CHECK(std::ranges::any_of(std::filesystem::directory_iterator(Pictures), [](const auto& Entry) {
        return Entry.path().filename().string().starts_with("yard-");
    }));
    test::SaveTestImage("editor_load_scene", Capture);
}

TEST_CASE("plana::editor files dropped on the window open the Import dialog one at a time", "[editor][shell]") {
    const test::ScopedTemporaryDirectory GameRoot("plana_editor_import_game");
    const test::ScopedTemporaryDirectory Sources("plana_editor_import_sources");
    const std::filesystem::path Sound = Sources.Path / "Door Creak.wav";
    std::filesystem::copy_file(test::GetContentDirectory() / "audio" / "blip.wav", Sound);
    const std::filesystem::path Blend = Sources.Path / "tree.blend";
    std::ofstream(Blend) << "Kaydara";
    ShellTestEditor Test(GameRoot.Path.string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());

    Test.Engine.GetPlatform().InjectOpenedFile(Sound.string());
    Test.Engine.GetPlatform().InjectOpenedFile(Blend.string());
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.Session.FindShellNode("dialog_box").has_value());
    CHECK(Test.Session.FindShellNode("dialog_field").has_value());

    // Import shows "Importing" for a frame, then copies the sound to the target the dialog filled in.
    Test.Click(ShellTestEditor::Center(Test.Node("dialog_confirm")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(std::filesystem::is_regular_file(GameRoot.Path / "audio" / "door_creak.wav"));

    // The next file is one Import does not take: the dialog says why and only Cancel closes it.
    CHECK(Test.Session.FindShellNode("dialog_box").has_value());
    CHECK_FALSE(Test.Session.FindShellNode("dialog_field").has_value());
    Test.Click(ShellTestEditor::Center(Test.Node("dialog_cancel")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());
    CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "models"));
}

TEST_CASE("plana::editor Engine help window shows its text and closes with its button", "[editor][shell]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::F1);
    REQUIRE(Test.Engine.StepFrames(3) == 3);
    REQUIRE(Test.Session.IsHelpOpen());
    CHECK(Test.Node("help_lines").SizePixels.y > 100.0f);

    Test.Click(ShellTestEditor::Center(Test.Node("help_close")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.IsHelpOpen());
    CHECK_FALSE(Test.Session.FindShellNode("help_window").has_value());
}

TEST_CASE(
    "plana::editor Profiler graph fits recent bars to its width and picks recent frames",
    "[editor][shell][slow]"
) {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    REQUIRE(Test.Engine.StepFrames(580) == 580);
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);

    Test.Click(ShellTestEditor::Center(Test.Node("tab_profiler")));
    const ui::UiNodeRect Graph = Test.Node("frame_graph");
    CHECK(Graph.SizePixels.x > 200.0f);
    CHECK(Test.Node("bar").SizePixels.x >= 3.0f);

    // The leftmost bar is the oldest shown bar, not the oldest in FrameHistory: it stays in the 600-frame ring buffer
    // while 30 new frames push the earliest history samples out.
    Test.Click(Graph.MinPixels + core::Vec2{2.0f, Graph.SizePixels.y * 0.5f});
    REQUIRE(Test.Session.FindShellNode("report_button").has_value());
    REQUIRE(Test.Engine.StepFrames(30) == 30);
    CHECK(Test.Session.FindShellNode("report_button").has_value());

    const core::Vec2 Grip = ShellTestEditor::Center(Test.Node("split_right"));
    Test.Pointer(Grip, true, true);
    Test.Pointer(Grip + core::Vec2{120.0f, 0.0f}, true, false);
    Test.Pointer(Grip + core::Vec2{120.0f, 0.0f}, false, true);
    CHECK(Test.Node("frame_graph").SizePixels.x == Graph.SizePixels.x + 120.0f);
    CHECK(Test.Node("bar").SizePixels.x >= 3.0f);

    Test.Click(ShellTestEditor::Center(Test.Node("report_button")));
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(Test.Session.FindShellNode("report_button").has_value());
}

TEST_CASE("plana::editor Details edits a material of the selected entity live and undoes it", "[editor][shell][undo]") {
    ShellTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    constexpr std::string_view Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Piece = World.Spawn("kit_piece");
    World.AddOrReplace<world::TransformComponent>(Piece);
    World.AddOrReplace<world::MeshComponent>(
        Piece,
        world::MeshComponent{.MeshAssetPath = core::MeshPath("engine://primitives/box")}
    );
    World.AddOrReplace<world::MaterialOverrideComponent>(
        Piece,
        world::MaterialOverrideComponent{.MaterialAssetPath = core::MaterialPath(core::PathText{Cloth})}
    );
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    Test.Session.SelectEntity(Piece);
    REQUIRE(Test.Engine.StepFrames(4) == 4);

    // A search opens every group: "roughn" leaves the Materials header, the material's group and its Roughness slider.
    Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
    Test.Engine.GetPlatform().InjectTextInput("roughn");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Rows = Test.Node("inspector_rows");
    const core::Vec2 OnSlider = Rows.MinPixels + core::Vec2{Rows.SizePixels.x * 0.55f, (24.0f * 2.0f) + 12.0f};
    const auto LiveRoughness = [&](std::string_view Material) -> std::optional<f32> {
        const auto Overrides = Test.Engine.GetMaterialOverrides();
        if (!Overrides || !Overrides->contains(Material)) {
            return std::nullopt;
        }
        return Overrides->find(Material)->second.RoughnessFactor;
    };

    Test.Click(OnSlider);
    const std::optional<f32> Edited = LiveRoughness(Cloth);
    REQUIRE(Edited.has_value());
    CHECK(Test.Commands.GetUndoStack().GetSteps().size() == 1u);

    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK_FALSE(LiveRoughness(Cloth).has_value());
    test::PressKey(Test.Engine.GetPlatform(), platform::KeyCode::KeyY, {platform::KeyCode::LeftControl});
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    CHECK(LiveRoughness(Cloth) == Edited);

    // The selected entity draws with another material now, so the same row edits that one.
    constexpr std::string_view Skin = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_2";
    World.Get<world::MaterialOverrideComponent>(Piece).MaterialAssetPath = core::MaterialPath(core::PathText{Skin});
    REQUIRE(Test.Engine.StepFrames(4) == 4);
    Test.Click(OnSlider);
    CHECK(LiveRoughness(Skin).has_value());
    CHECK(LiveRoughness(Cloth) == Edited);
}

#if defined(PLANA_HAS_COOKER)
TEST_CASE("plana::editor Details shows a character's humanoid bones and picks another joint", "[editor][shell]") {
    const test::ScopedTemporaryDirectory GameRoot("plana_editor_bones_game");
    ShellTestEditor Test(GameRoot.Path.string());
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.Engine.ClearWorldScene("empty");
    const std::filesystem::path Source = test::GetContentDirectory() / "models/ual_mannequin/ual_mannequin.glb";
    const core::Json Import{{"source_path", Source.string()}, {"target", "game://models/dummy"}};
    REQUIRE(Test.Commands.Invoke("asset_import", Import, agent::EditSource::Human()));
    const core::Json Prefab{{"prefab", "game://prefabs/dummy.prefab.json"}};
    REQUIRE(Test.Commands.Invoke("prefab_spawn", Prefab, agent::EditSource::Human()));
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    const world::World& World = Test.Engine.GetWorld();
    world::EntityId Dummy{};
    World.Each<world::MeshComponent>([&](world::EntityId Entity, const world::MeshComponent&) {
        Dummy = Entity;
    });
    Test.Session.SelectEntity(Dummy);
    REQUIRE(Test.Engine.StepFrames(4) == 4);

    const auto SaveImage = [&](std::string_view Name) {
        render::ImageRgba8 Capture{};
        REQUIRE(Test.Engine.RenderAndCaptureOffscreen(Capture, true));
        test::SaveTestImage(Name, Capture);
    };

    // "left toes" leaves the Humanoid Bones header, its Body group and the bone.
    Test.Click(ShellTestEditor::Center(Test.Node("details_search")));
    Test.Engine.GetPlatform().InjectTextInput("left toes");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    const ui::UiNodeRect Rows = Test.Node("inspector_rows");
    SaveImage("editor_humanoid_bones");
    Test.Click(Rows.MinPixels + core::Vec2{Rows.SizePixels.x * 0.7f, (24.0f * 2.0f) + 12.0f});
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    SaveImage("editor_humanoid_bone_pick");
    CHECK(Test.Session.FindShellNode("dialog_choices").has_value());
    Test.Engine.GetPlatform().InjectTextInput("ball_leaf_l");
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click(ShellTestEditor::Center(Test.Node("dialog_confirm")));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK_FALSE(Test.Session.FindShellNode("dialog_box").has_value());
    const core::Json File = test::ValueOf(Test.Engine.GetVfs().ReadJson("game://models/dummy.glb.cook.json"));
    CHECK(File["humanoid_bones"] == core::Json{{"leftToes", "ball_leaf_l"}});
}
#endif

#endif
