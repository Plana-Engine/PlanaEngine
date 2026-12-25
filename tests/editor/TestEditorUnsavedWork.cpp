// The Editor never drops unsaved work, or a file, without asking the person first: whatever kind of edit it is, whoever
// made it and whatever is about to replace it.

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

#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AiChatRestart.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Uuid.h"
#include "plana/editor/EditorApp.h"
#include "plana/gameplay/GameState.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* PostUuid = "018f3a10-0000-4000-8000-0000000000e1";
constexpr std::string_view YardPath = "game://scenes/yard.scene.json";
constexpr std::string_view RoomPath = "game://scenes/room.scene.json";

[[nodiscard]] agent::EditSource Ai() {
    return agent::EditSource::Agent("chat");
}

// The Editor, paused, on the saved yard scene of a small game; its room scene holds an entity with the same uuid.
struct WorkEditor {
    test::ScopedTemporaryDirectory Folder{"plana_editor_unsaved_work"};
    std::filesystem::path GameRoot = Folder.Path / "game";
    std::filesystem::path ChatDirectory = Folder.Path / "ai_chat";
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    WorkEditor() {
        std::filesystem::create_directories(GameRoot / "scenes");
        std::filesystem::create_directories(ChatDirectory);
        // An agent that never starts, so a test never reaches a real one.
        std::ofstream(ChatDirectory / "agents.json") << core::ToCompactJsonText({
            {"agents",
             core::Json::MakeArray({{
                 {"id", "none"},
                 {"display_name", "No Agent"},
                 {"commands", core::Json::MakeArray({core::Json::MakeArray({"plana-test-no-such-agent"})})},
                 {"setup_hint", ""},
             }})},
        });
        WriteScene("yard");
        WriteScene("room");
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-editor-unsaved-work-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.GameContentRootDirectory = GameRoot.string();
        Config.InitialScenePath = std::string(YardPath);
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        Started = Engine.Initialize(Config).has_value();
    }
    ~WorkEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }
    WorkEditor(const WorkEditor&) = delete;
    WorkEditor& operator=(const WorkEditor&) = delete;

    void WriteScene(const std::string& Name) const {
        std::ofstream(GameRoot / "scenes" / (Name + ".scene.json")) << core::ToCanonicalJsonText({
            {"schema_version", 5},
            {"scene_name", Name},
            {"entities",
             {{{"uuid", PostUuid},
               {"name", "Post"},
               {"components", {{"Transform", core::Json::MakeObject()}, {"PointLight", core::Json::MakeObject()}}}}}},
        });
    }
    void OpenEditor() {
        OpenEditor({.StartPaused = true, .AiChatStateDirectory = platform::PathToUtf8(ChatDirectory)});
    }
    void OpenEditor(const editor::EditorConfig& Config) {
        REQUIRE(Session.Initialize(Commands, Config));
        REQUIRE(Engine.StepFrames(2) == 2);
    }

    void Run(
        std::string_view Command,
        const core::Json& Params,
        const agent::EditSource& Source = agent::EditSource::Human()
    ) {
        const core::Result<core::Json> Done = Commands.Invoke(Command, Params, Source);
        INFO(Command << ": " << (Done ? "" : Done.error().Message));
        REQUIRE(Done.has_value());
    }
    void MovePost(f64 X) {
        Run("entity_patch", {{"uuid", PostUuid}, {"components", {{"Transform", {{"position", {X, 0.0, 0.0}}}}}}});
    }
    [[nodiscard]] world::EntityId FindPost() const {
        return Engine.GetWorld().FindEntityByUuid(test::ValueOf(core::Uuid::Parse(PostUuid)));
    }
    [[nodiscard]] bool IsPostMoved(f64 X) const {
        const world::EntityId Post = FindPost();
        return Post.IsValid() && Engine.GetWorld().Get<world::TransformComponent>(Post).Position.X == X;
    }
    // The game goes to its room scene while it plays, as through a door.
    void PlayIntoRoom() {
        Engine.SetSimulationPaused(false);
        REQUIRE(Engine.StepFrames(2) == 2);
        Engine.GetWorld().SendRequest(gameplay::SceneLoadRequest{.Path = core::ScenePath(RoomPath)});
        REQUIRE(Engine.StepFrames(3) == 3);
        REQUIRE(Engine.GetLoadedScenePath() == RoomPath);
        Engine.SetSimulationPaused(true);
        REQUIRE(Engine.StepFrames(1) == 1);
    }

    void Press(platform::KeyCode Key, std::initializer_list<platform::KeyCode> Held = {}) {
        test::PressKey(Engine.GetPlatform(), Key, Held);
        Engine.StepFrames(2);
    }
    void Type(std::string_view Text) {
        Engine.GetPlatform().InjectTextInput(Text);
        REQUIRE(Engine.StepFrames(2) == 2);
    }
    void Click(core::Vec2 At) {
        // The click may close the Editor, so not every frame has to run.
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = At;
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            Engine.StepFrames(1);
        }
        Engine.StepFrames(2);
    }
    [[nodiscard]] ui::UiNodeRect Node(std::string_view Name) const {
        INFO(Name);
        return test::ValueOf(Session.FindShellNode(Name));
    }
    void ClickNode(std::string_view Name) {
        const ui::UiNodeRect Rect = Node(Name);
        Click(Rect.MinPixels + (Rect.SizePixels * 0.5f));
    }
    void RunMenuRow(std::string_view Search) {
        Press(platform::KeyCode::KeyP, {platform::KeyCode::LeftControl});
        Type(Search);
        ClickNode("dialog_confirm");
    }
    void Save() {
        Press(platform::KeyCode::KeyS, {platform::KeyCode::LeftControl});
    }
    void CloseWindow() {
        platform::InputFrame Close{};
        Close.QuitRequested = true;
        Engine.GetPlatform().InjectInput(Close);
        Engine.StepFrames(2);
    }
    // The Editor is still open and a dialog waits for the person.
    [[nodiscard]] bool Asks() const {
        return !Engine.GetPlatform().ShouldQuit() && Session.FindShellNode("dialog_box").has_value();
    }
    [[nodiscard]] std::string ReadScene(std::string_view Name) const {
        return test::ValueOf(Engine.GetVfs().ReadText(std::format("game://scenes/{}.scene.json", Name)));
    }
};

[[nodiscard]] core::Json MakeTuningPatch() {
    return {{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", 77.0}}}};
}

[[nodiscard]] core::Json MakeFire() {
    return {
        {"schema_version", 1},
        {"emitters",
         core::Json::MakeArray({
             {{"name", "flames"},
              {"spawn", {{"rate_per_sec", 40.0}}},
              {"init", core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.5}}, {{"type", "Size"}, {"m", 0.2}}})},
              {"render", {{"type", "Sprite"}}}},
         })},
    };
}

}  // namespace

TEST_CASE("plana::editor closing asks about every kind of unsaved edit", "[editor][shell][unsaved_edits]") {
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    SECTION("a material look") {
        Test.OpenEditor();
        Test.Run(
            "material_patch",
            {{"path", "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5"}, {"fields", {{"role", "Hair"}}}}
        );
    }
    SECTION("a tuning value an AI changed") {
        Test.OpenEditor();
        Test.Run("tuning_patch", MakeTuningPatch(), Ai());
    }
    SECTION("a tuning value a restart carried over") {
        Test.Run("tuning_patch", MakeTuningPatch());
        Test.OpenEditor();
    }
    SECTION("the scene Play began in, while the game is in another one") {
        Test.OpenEditor();
        Test.MovePost(3.0);
        Test.PlayIntoRoom();
    }
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.CloseWindow();
    CHECK(Test.Asks());
}

TEST_CASE("plana::editor Save writes a tuning value an AI changed", "[editor][shell][unsaved_edits]") {
    const std::filesystem::path Content = test::GetContentDirectory() / "tuning" / "animation.json";
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    REQUIRE_FALSE(std::filesystem::exists(Content));
    // The engine's config goes to this folder instead of the repository.
    const std::filesystem::path Engine = Test.Folder.Path / "engine";
    std::filesystem::create_directories(Engine);
    Test.Engine.GetVfs().MountDirectory("engine", Engine.string(), 1000, true);
    Test.OpenEditor();
    Test.Run("tuning_patch", MakeTuningPatch(), Ai());
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Save();
    CHECK(std::filesystem::exists(Engine / "tuning" / "animation.json"));
    CHECK_FALSE(std::filesystem::exists(Content));
}

TEST_CASE(
    "plana::editor leaving a game's other scene asks about the edits of the first",
    "[editor][shell][unsaved_edits]"
) {
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.OpenEditor();
    SECTION("a new scene drops the first scene's edits") {
        Test.MovePost(3.0);
        Test.PlayIntoRoom();
        Test.RunMenuRow("empty scene");
        CHECK(Test.Asks());
        CHECK(Test.Engine.GetLoadedScenePath() == RoomPath);
    }
    SECTION("Stop drops the edits of the scene the game went to") {
        Test.PlayIntoRoom();
        Test.MovePost(3.0);
        Test.Press(platform::KeyCode::Escape, {platform::KeyCode::LeftShift});
        CHECK(Test.Asks());
        CHECK(Test.IsPostMoved(3.0));
    }
}

TEST_CASE("plana::editor a value still being typed is part of a save", "[editor][shell][unsaved_edits]") {
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.OpenEditor();
    Test.Session.SelectEntity(Test.FindPost());
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    // The search leaves the PointLight header, then its RangeM row, whose number field is at the right end.
    Test.ClickNode("details_search");
    Test.Type("RangeM");
    const ui::UiNodeRect Rows = Test.Node("inspector_rows");
    Test.Click(Rows.MinPixels + core::Vec2{Rows.SizePixels.x - 40.0f, 24.0f + 12.0f});
    test::EraseText(Test.Engine.GetPlatform(), "8");
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Type("3.5");
    const auto GetRange = [&Test] {
        return std::as_const(Test.Engine.GetWorld()).Get<world::PointLightComponent>(Test.FindPost()).RangeM;
    };
    SECTION("Enter") {
        Test.Engine.GetPlatform().InjectTextEditKey(platform::KeyCode::Enter);
        REQUIRE(Test.Engine.StepFrames(2) == 2);
        CHECK(GetRange() == 3.5f);
    }
    SECTION("Ctrl+S") {
        Test.Save();
        CHECK(GetRange() == 3.5f);
        CHECK(Test.ReadScene("yard").contains("3.5"));
    }
    SECTION("the window's close button") {
        Test.CloseWindow();
        CHECK(Test.Asks());
    }
}

TEST_CASE("plana::editor saving to a new name asks before it replaces another scene", "[editor][shell]") {
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.WriteScene("untitled");
    const std::string Other = Test.ReadScene("untitled");
    Test.OpenEditor();
    Test.RunMenuRow("empty scene");
    REQUIRE(Test.Engine.GetLoadedScenePath().empty());
    Test.Run("entity_spawn", {{"name", "Bench"}});
    Test.Save();
    REQUIRE(Test.Asks());
    Test.ClickNode("dialog_confirm");
    CHECK(Test.ReadScene("untitled") == Other);
}

TEST_CASE("plana::editor an AI does not drop the person's unsaved edits", "[editor][shell][unsaved_edits][ai_chat]") {
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    Test.OpenEditor();
    Test.MovePost(3.0);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    const auto Ask = [&Test](std::string_view Command, const core::Json& Params) {
        const core::Result<core::Json> Done = Test.Commands.Invoke(Command, Params, Ai());
        UNSCOPED_INFO(Command << ": " << (Done ? "accepted" : Done.error().Message));
        Test.Engine.StepFrames(2);
    };
    SECTION("opening a scene") {
        Ask("scene_load", {{"path", RoomPath}});
    }
    SECTION("reloading the scene") {
        Ask("scene_reload", core::Json::MakeObject());
    }
    SECTION("clearing the scene") {
        Ask("scene_clear", core::Json::MakeObject());
    }
    SECTION("closing the Editor") {
        Ask("engine_quit", core::Json::MakeObject());
    }
    CHECK_FALSE(Test.Engine.GetPlatform().ShouldQuit());
    CHECK(Test.Engine.GetLoadedScenePath() == YardPath);
    CHECK(Test.IsPostMoved(3.0));
    CHECK_FALSE(Test.Engine.GetSceneEdits().IsEmpty());
}

TEST_CASE("plana::editor a restart loses no unsaved work", "[editor][unsaved_edits]") {
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    const editor::EditorConfig Config{
        .StartPaused = true,
        .AiChatStateDirectory = platform::PathToUtf8(Test.ChatDirectory),
        .KeepUnsavedEdits = true,
    };
    Test.OpenEditor(Config);
    const std::filesystem::path Kept = Test.ChatDirectory / "fast_restart.json";
    Test.MovePost(3.0);
    REQUIRE(Test.Engine.WriteFastRestart(platform::PathToUtf8(Kept)));
    Test.Commands.GetUnsavedEditsFile().LeaveForNextRun(Test.Engine);
    Test.Session.Shutdown();
    REQUIRE(Test.Engine.LoadScene(YardPath));
    REQUIRE_FALSE(Test.IsPostMoved(3.0));

    agent::AiChatRestartPlan Plan;
    Plan.ScenePath = std::string(YardPath);
    Plan.FastRestartPath = platform::PathToUtf8(Kept);
    Plan.ResultPath = platform::PathToUtf8(Test.ChatDirectory / "restart_result.json");
    REQUIRE(agent::WriteAiChatRestartPlan(platform::PathToUtf8(Test.ChatDirectory / "restart_plan.json"), Plan));
    std::ofstream(Test.ChatDirectory / "restart_result.json")
        << R"({"build_exit_code": 0, "engine_stopped": false, "build_sec": 1.0, "launched_unix_ms": 1797000000000})";

    SECTION("the next run goes on where this one was") {
        Test.OpenEditor(Config);
        CHECK_FALSE(Test.Asks());
    }
    SECTION("a next run that cannot read the save offers the edits") {
        std::string Text = test::ValueOf(Test.Engine.GetVfs().ReadText(platform::PathToUtf8(Kept)));
        const std::string_view Version = "\"schema_version\"";
        REQUIRE(Text.contains(Version));
        Text.replace(Text.find(Version), Version.size(), "\"other_version\"");
        std::ofstream(Kept) << Text;
        Test.OpenEditor(Config);
        REQUIRE_FALSE(Test.IsPostMoved(3.0));
        REQUIRE(Test.Asks());
        Test.ClickNode("dialog_confirm");
    }
    CHECK(Test.IsPostMoved(3.0));
    CHECK_FALSE(Test.Engine.GetSceneEdits().IsEmpty());
}

TEST_CASE(
    "plana::editor undo after an effect's Save As leaves the first effect's file alone",
    "[editor][particles][undo]"
) {
    WorkEditor Test;
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor shell test");
    }
    constexpr std::string_view FirePath = "game://particles/fire.particle.json";
    std::filesystem::create_directories(Test.GameRoot / "particles");
    std::ofstream(Test.GameRoot / "particles" / "fire.particle.json") << core::ToCanonicalJsonText(MakeFire());
    const std::string FireFile = test::ValueOf(Test.Engine.GetVfs().ReadText(FirePath));
    REQUIRE(Test.Engine.LoadScene(FirePath));
    Test.OpenEditor();
    Test.Run("particle_patch", {{"patch", {{"emitters", {{"flames", {{"spawn", {{"rate_per_sec", 90.0}}}}}}}}}});
    Test.RunMenuRow("save scene as");
    REQUIRE(Test.Asks());
    test::EraseText(Test.Engine.GetPlatform(), FirePath);
    REQUIRE(Test.Engine.StepFrames(1) == 1);
    Test.Type("game://particles/blaze.particle.json");
    Test.ClickNode("dialog_confirm");
    REQUIRE(Test.Engine.FindOpenParticleEffect() == "game://particles/blaze.particle.json");
    REQUIRE(test::ValueOf(Test.Engine.GetVfs().ReadText(FirePath)) == FireFile);

    Test.Press(platform::KeyCode::KeyZ, {platform::KeyCode::LeftControl});
    Test.Save();
    CHECK(test::ValueOf(Test.Engine.GetVfs().ReadText(FirePath)) == FireFile);
}

#endif
