// The Editor's keys that change how the 3D view is drawn, how fast the game plays and what is captured.

#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/Types.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/InputFrame.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ViewTestEditor {
    test::ScopedTemporaryDirectory Captures{"plana_editor_view_keys"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    ViewTestEditor() {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-editor-view-keys-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.CaptureDirectory = Captures.Path.string();
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        Started = Engine.Initialize(Config).has_value() &&
            Session.Initialize(Commands, editor::EditorConfig{.StartPaused = true}) && Engine.StepFrames(2) == 2;
    }

    ~ViewTestEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    ViewTestEditor(const ViewTestEditor&) = delete;
    ViewTestEditor& operator=(const ViewTestEditor&) = delete;

    void Press(platform::KeyCode Key, std::initializer_list<platform::KeyCode> Held = {}) {
        test::PressKey(Engine.GetPlatform(), Key, Held);
        REQUIRE(Engine.StepFrames(2) == 2);
    }

    [[nodiscard]] render::VisualizationMode GetMode() const {
        return Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>().VisualizationMode;
    }

    [[nodiscard]] const world::DebugDrawParams& GetDebugDraw() const {
        return Engine.GetWorld().GetTuning<world::DebugDrawParams>();
    }

    [[nodiscard]] usize CountCaptures(std::string_view Prefix) const {
        const std::filesystem::recursive_directory_iterator Files(Captures.Path);
        return static_cast<usize>(std::ranges::count_if(Files, [Prefix](const auto& Entry) {
            return Entry.is_regular_file() && Entry.path().filename().string().starts_with(Prefix);
        }));
    }
};

}  // namespace

TEST_CASE("plana::editor keys pick how the view is drawn, one undo step each", "[editor][shell][undo]") {
    using platform::KeyCode;
    using render::VisualizationMode;
    ViewTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor view key test");
    }
    REQUIRE(Test.GetMode() == VisualizationMode::Lit);
    constexpr std::array Keys = {
        std::pair{KeyCode::Digit2, VisualizationMode::Wireframe},
        std::pair{KeyCode::Digit3, VisualizationMode::Unlit},
        std::pair{KeyCode::Digit5, VisualizationMode::DetailLighting},
        std::pair{KeyCode::Digit6, VisualizationMode::LightingOnly},
        std::pair{KeyCode::Digit7, VisualizationMode::LightComplexity},
        std::pair{KeyCode::Digit4, VisualizationMode::Lit},
    };
    for (const auto& [Key, Mode] : Keys) {
        Test.Press(Key, {KeyCode::LeftAlt});
        CHECK(Test.GetMode() == Mode);
    }
    Test.Press(KeyCode::KeyZ, {KeyCode::LeftControl});
    CHECK(Test.GetMode() == VisualizationMode::LightComplexity);
    Test.Press(KeyCode::KeyY, {KeyCode::LeftControl});
    REQUIRE(Test.GetMode() == VisualizationMode::Lit);

    // F3 goes through the modes and comes back to the first.
    std::vector<VisualizationMode> Seen;
    do {
        Test.Press(KeyCode::F3);
        REQUIRE(std::ranges::find(Seen, Test.GetMode()) == Seen.end());
        Seen.push_back(Test.GetMode());
    } while (Test.GetMode() != VisualizationMode::Lit);
    CHECK(Seen.size() > Keys.size());
}

TEST_CASE("plana::editor F6 hides the debug drawing and brings the same one back", "[editor][shell]") {
    using platform::KeyCode;
    ViewTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor view key test");
    }
    REQUIRE(Test.Engine.PatchTuning(world::DebugDrawParams::TuningName, {{"physics_colliders", true}}));
    REQUIRE(Test.GetDebugDraw().Cameras);
    REQUIRE_FALSE(Test.GetDebugDraw().HumanoidSkeleton);

    Test.Press(KeyCode::F6);
    CHECK_FALSE(Test.GetDebugDraw().Cameras);
    CHECK_FALSE(Test.GetDebugDraw().PlayerStarts);
    CHECK_FALSE(Test.GetDebugDraw().PhysicsColliders);

    Test.Press(KeyCode::F6);
    CHECK(Test.GetDebugDraw().Cameras);
    CHECK(Test.GetDebugDraw().PlayerStarts);
    CHECK(Test.GetDebugDraw().PhysicsColliders);
    CHECK_FALSE(Test.GetDebugDraw().HumanoidSkeleton);
}

TEST_CASE("plana::editor keys change the play speed step by step and stop at the ends", "[editor][shell]") {
    using platform::KeyCode;
    ViewTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor view key test");
    }
    REQUIRE(Test.Engine.GetPlaySpeed() == 1.0);
    const auto PressToTheEnd = [&Test](KeyCode Key) {
        for (f64 Before = 0.0; Before != Test.Engine.GetPlaySpeed();) {
            Before = Test.Engine.GetPlaySpeed();
            Test.Press(Key, {KeyCode::LeftControl});
        }
        return Test.Engine.GetPlaySpeed();
    };
    Test.Press(KeyCode::Minus, {KeyCode::LeftControl});
    const f64 OneSlower = Test.Engine.GetPlaySpeed();
    CHECK(OneSlower < 1.0);
    const f64 Slowest = PressToTheEnd(KeyCode::Minus);
    CHECK(Slowest > 0.0);
    CHECK(Slowest < OneSlower);
    CHECK(PressToTheEnd(KeyCode::Equals) > 1.0);
}

TEST_CASE("plana::editor keys capture the view and record it", "[editor][shell]") {
    using platform::KeyCode;
    ViewTestEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor view key test");
    }
    Test.Press(KeyCode::F11, {KeyCode::LeftShift});
    CHECK(Test.CountCaptures("screenshot_") > 0u);

    const agent::SceneRecorder& Recorder = Test.Commands.GetRecorder();
    Test.Press(KeyCode::F12, {KeyCode::LeftShift});
    REQUIRE(Recorder.GetPhase() == agent::SceneRecorderPhase::Recording);
    REQUIRE(Test.Engine.StepFrames(10) == 10);
    CHECK(Test.Engine.IsSimulationPaused());
    Test.Press(KeyCode::F12, {KeyCode::LeftShift});
    CHECK(Recorder.GetPhase() != agent::SceneRecorderPhase::Recording);
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (Test.CountCaptures("lookdev_day_") == 0u && std::chrono::steady_clock::now() < Deadline) {
        REQUIRE(Test.Engine.StepFrames(1) == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(Test.CountCaptures("lookdev_day_") > 0u);
}

#endif
