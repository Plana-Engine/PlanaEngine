// The Editor's AI Chat as a person uses it, with a stand-in agent that writes down what reaches it.

#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "AiChatUndo.h"
#include "EditorShell.h"
#include "PrefabYard.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"

using namespace plana;

namespace {

using platform::KeyCode;

struct ChatEditor {
    test::PrefabYard Yard;
    test::ScopedTemporaryDirectory Folder{"plana_ai_chat_panel"};
    std::filesystem::path StateDirectory = Folder.Path / "ai_chat";
    editor::EditorSession Session;

    ChatEditor() {
        std::filesystem::create_directories(StateDirectory);
        std::ofstream(StateDirectory / "agents.json") << core::ToCompactJsonText({
            {"agents", core::Json::MakeArray({MakeAgent("claude", "First Agent"), MakeAgent("codex", "Second Agent")})},
        });
        Yard.Write(test::PrefabYard::YardPath, test::PrefabYard::MakeYard());
        if (!Yard.Open(test::MakeGpuSceneConfig("plana-ai-chat-panel", {}, 1280, 720))) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping AI Chat panel test");
        }
    }
    ~ChatEditor() {
        Session.Shutdown();
    }
    ChatEditor(const ChatEditor&) = delete;
    ChatEditor& operator=(const ChatEditor&) = delete;

    [[nodiscard]] core::Json MakeAgent(std::string_view Id, std::string_view Name) const {
        const std::vector<std::string> Command{
            PLANA_TEST_FAKE_ACP_AGENT_PATH,
            "--system-prompt",
            "--log",
            platform::PathToUtf8(LogOf(Id)),
        };
        return {
            {"id", Id},
            {"display_name", Name},
            {"commands", core::Json::MakeArray({Command})},
            {"setup_hint", ""},
        };
    }
    [[nodiscard]] std::filesystem::path LogOf(std::string_view AgentId) const {
        return Folder.Path / (std::string(AgentId) + ".log");
    }
    void Open(bool ConnectAiChatAtStart = false) {
        REQUIRE(Session.Initialize(
            Yard.GetCommands(),
            {.ConnectAiChatAtStart = ConnectAiChatAtStart,
             .StartPaused = true,
             .AiChatStateDirectory = platform::PathToUtf8(StateDirectory)}
        ));
        Step(2);
    }

    void Step(u64 Frames) {
        REQUIRE(Yard.GetEngine().StepFrames(Frames) == Frames);
    }
    void StepUntil(const std::function<bool()>& Condition) {
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!Condition() && std::chrono::steady_clock::now() < Deadline) {
            Step(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(Condition());
    }
    void ClickAt(core::Vec2 At) {
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = At;
            Frame.SetKeyDown(KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(KeyCode::MouseLeft, Down);
            Yard.GetEngine().GetPlatform().InjectInput(Frame);
            Step(1);
        }
        Step(2);
    }
    [[nodiscard]] ui::UiNodeRect Rect(std::string_view Node) const {
        return test::ValueOf(Session.FindShellNode(Node));
    }
    void Click(std::string_view Node) {
        ClickAt(Rect(Node).MinPixels + (Rect(Node).SizePixels * 0.5f));
    }
    void Press(KeyCode Key, std::initializer_list<KeyCode> Held = {}) {
        test::PressKey(Yard.GetEngine().GetPlatform(), Key, Held);
        Step(2);
    }
    void Type(std::string_view Text) {
        Yard.GetEngine().GetPlatform().InjectTextInput(Text);
        Step(2);
    }
    void Enter() {
        Yard.GetEngine().GetPlatform().InjectTextEditKey(KeyCode::Enter);
        Step(2);
    }
    void Say(std::string_view Text) {
        Click("chat_input");
        Type(Text);
        Enter();
    }
    [[nodiscard]] bool HasDialog() const {
        return Session.FindShellNode("dialog_confirm").has_value();
    }

    [[nodiscard]] std::string ReadLog(std::string_view AgentId = "claude") const {
        std::ifstream Stream(LogOf(AgentId));
        return {std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
    }
    [[nodiscard]] bool Reached(std::string_view Text, std::string_view AgentId = "claude") const {
        return ReadLog(AgentId).contains(Text);
    }
    [[nodiscard]] usize CountInLog(std::string_view Text) const {
        const std::string Log = ReadLog();
        usize Count = 0;
        for (usize At = Log.find(Text); At != std::string::npos; At = Log.find(Text, At + 1u)) {
            ++Count;
        }
        return Count;
    }
};

}  // namespace

TEST_CASE("The result of a restart does not take the keyboard to the AI Chat", "[editor][ai_chat]") {
    ChatEditor Editor;
    std::ofstream(Editor.StateDirectory / "restart_plan.json") << core::ToCompactJsonText({
        {"result_path", platform::PathToUtf8(Editor.StateDirectory / "restart_result.json")},
        {"log_path", platform::PathToUtf8(Editor.StateDirectory / "rebuild.log")},
    });
    std::ofstream(Editor.StateDirectory / "restart_result.json")
        << core::ToCompactJsonText({{"build_exit_code", 0}, {"engine_stopped", false}});
    Editor.Open(true);
    Editor.StepUntil([&] {
        return Editor.Reached("The rebuild succeeded");
    });
    Editor.Type("typed elsewhere");
    Editor.Enter();
    Editor.Say("after it");
    Editor.StepUntil([&] {
        return Editor.Reached("after it");
    });
    CHECK_FALSE(Editor.Reached("typed elsewhere"));
}

TEST_CASE("A new AI chat asks first, forgets the old conversation and keeps the draft", "[editor][ai_chat]") {
    ChatEditor Editor;
    Editor.Open();
    Editor.Say("hello");
    Editor.StepUntil([&] {
        return Editor.Reached("hello");
    });
    Editor.Click("chat_new");
    REQUIRE(Editor.HasDialog());
    Editor.Press(KeyCode::Escape);
    REQUIRE_FALSE(Editor.HasDialog());
    Editor.Step(5);
    CHECK(Editor.CountInLog("initialize") == 1u);

    Editor.Press(KeyCode::KeyP, {KeyCode::LeftControl});
    REQUIRE(Editor.HasDialog());
    Editor.Press(KeyCode::KeyN, {KeyCode::LeftControl});
    Editor.Press(KeyCode::Escape);
    CHECK_FALSE(Editor.HasDialog());

    Editor.Click("chat_input");
    Editor.Type("my draft");
    Editor.Press(KeyCode::KeyN, {KeyCode::LeftControl});
    REQUIRE(Editor.HasDialog());
    Editor.Click("dialog_confirm");
    REQUIRE_FALSE(Editor.HasDialog());
    Editor.Enter();
    Editor.StepUntil([&] {
        return Editor.Reached("my draft");
    });
    CHECK(Editor.CountInLog("session/new") == 2u);
    CHECK(Editor.CountInLog("session/load") == 0u);
}

TEST_CASE("The AI chat takes several lines and brings sent messages back with Up", "[editor][ai_chat]") {
    ChatEditor Editor;
    Editor.Open();
    platform::Platform& Window = Editor.Yard.GetEngine().GetPlatform();
    const f32 OneLine = Editor.Rect("chat_input").SizePixels.y;
    Editor.Click("chat_input");
    Editor.Type("first");
    Window.InjectTextEditKey(KeyCode::Enter, true);
    Editor.Type("second");
    CHECK(Editor.Rect("chat_input").SizePixels.y > OneLine + 8.0f);
    Editor.Enter();
    Editor.StepUntil([&] {
        return Editor.Reached("first\nsecond");
    });
    Editor.Say("another");
    Editor.StepUntil([&] {
        return Editor.CountInLog("another") == 1u;
    });
    Window.InjectTextEditKey(KeyCode::Up);
    Editor.Step(2);
    Editor.Enter();
    Editor.StepUntil([&] {
        return Editor.CountInLog("another") == 2u;
    });
}

TEST_CASE("A file dropped on the AI chat goes into the message, not to Import", "[editor][ai_chat]") {
    ChatEditor Editor;
    Editor.Open();
    Editor.Click("chat_input");
    Editor.Type("look at this");
    const ui::UiNodeRect Input = Editor.Rect("chat_input");
    platform::InputFrame Pointer{};
    Pointer.PointerPosition = Input.MinPixels + (Input.SizePixels * 0.5f);
    Editor.Yard.GetEngine().GetPlatform().InjectInput(Pointer);
    Editor.Yard.GetEngine().GetPlatform().InjectOpenedFile("/art/rock.png");
    Editor.Step(2);
    CHECK_FALSE(Editor.HasDialog());
    Editor.Enter();
    Editor.StepUntil([&] {
        return Editor.Reached("look at this\n/art/rock.png");
    });
}

TEST_CASE("The AI agent is chosen from a list and changes only after a yes", "[editor][ai_chat]") {
    ChatEditor Editor;
    Editor.Open();
    Editor.Say("hello");
    Editor.StepUntil([&] {
        return Editor.Reached("hello");
    });
    Editor.Click("chat_agent");
    REQUIRE(Editor.HasDialog());
    Editor.Type("Second");
    Editor.Enter();
    REQUIRE(Editor.HasDialog());
    CHECK_FALSE(Editor.Reached("initialize", "codex"));
    Editor.Click("dialog_confirm");
    Editor.Say("hello there");
    Editor.StepUntil([&] {
        return Editor.Reached("hello there", "codex");
    });
    CHECK_FALSE(Editor.Reached("session/load", "codex"));
}

TEST_CASE("Stop ends the AI's reply and the build it asked for, not the messages after it", "[editor][ai_chat]") {
    ChatEditor Editor;
    Editor.Open();
    const core::Vec2 NewChat = Editor.Rect("chat_new").MinPixels;
    Editor.Say("wait here");
    Editor.StepUntil([&] {
        return Editor.Reached("wait here");
    });
    CHECK(Editor.Rect("chat_new").MinPixels == NewChat);
    Editor.Say("second message");
    REQUIRE(Editor.Yard.GetCommands()
                .Invoke("engine_rebuild_restart", core::Json::MakeObject(), agent::EditSource::Agent("ai_chat"))
                .has_value());
    Editor.Step(2);
    CHECK_FALSE(Editor.Reached("second message"));
    Editor.Click("chat_button");
    Editor.StepUntil([&] {
        return Editor.Reached("second message");
    });
    CHECK(Editor.CountInLog("session/cancel") == 1u);
    CHECK_FALSE(std::filesystem::exists(Editor.StateDirectory / "rebuild.log"));
    Editor.Say("third message");
    Editor.StepUntil([&] {
        return Editor.Reached("third message");
    });
    CHECK(Editor.Reached("rebuild: the person stopped it"));
    CHECK(Editor.Rect("chat_new").MinPixels == NewChat);
}

TEST_CASE("Every answer that the AI's question offers has its button", "[editor][ai_chat]") {
    ChatEditor Editor;
    Editor.Open();
    Editor.Say("ask many");
    Editor.StepUntil([&] {
        return Editor.Session.FindShellNode("choice").has_value();
    });
    Editor.Step(4);
    constexpr f32 RowPixels = 24.0f;
    const ui::UiNodeRect First = Editor.Rect("choice");
    Editor.ClickAt(First.MinPixels + (First.SizePixels * 0.5f) + core::Vec2{0.0f, RowPixels * 4.0f});
    Editor.StepUntil([&] {
        return Editor.Reached("chose ");
    });
    CHECK(Editor.Reached("chose five"));
    Editor.Step(2);
    CHECK_FALSE(Editor.Session.FindShellNode("choice").has_value());
}

namespace {

void Git(const std::filesystem::path& Directory, std::vector<std::string> Arguments) {
    Arguments.insert(
        Arguments.begin(),
        {"-c", "user.name=plana-test", "-c", "user.email=plana-test@example.invalid", "-c", "commit.gpgsign=false"}
    );
    platform::ChildProcess Process;
    const core::Result<void> Started = Process.Start(
        {.ExecutablePath = platform::FindExecutableOnPath("git"), .Arguments = std::move(Arguments)},
        platform::PathToUtf8(Directory)
    );
    REQUIRE(Started);
    while (!Process.GetExitCode().has_value()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(Process.GetExitCode() == 0);
}

void WaitForWork(editor::AiChatUndo& Undo) {
    while (Undo.IsWorking()) {
        Undo.Update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

}  // namespace

TEST_CASE("A reply cut off by a crash can still be undone in the next run", "[editor][ai_chat][undo]") {
    if (platform::FindExecutableOnPath("git").empty()) {
        SKIP("git is not on PATH");
    }
    const test::ScopedTemporaryDirectory Folder("plana_ai_chat_cut_off");
    const std::filesystem::path Repository = Folder.Path / "repository";
    const std::filesystem::path Kept = Folder.Path / "undo";
    const std::filesystem::path File = Repository / "code.txt";
    std::filesystem::create_directories(Repository);
    const auto Read = [&File] {
        std::ifstream Stream(File);
        return std::string(std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>());
    };
    std::ofstream(File) << "committed";
    Git(Repository, {"init", "-q"});
    Git(Repository, {"add", "-A"});
    Git(Repository, {"commit", "-q", "-m", "base"});
    std::ofstream(File) << "mine";

    test::PrefabYard Yard;
    Yard.Write(test::PrefabYard::YardPath, test::PrefabYard::MakeYard());
    REQUIRE(Yard.Open());
    editor::EditorShell Shell;
    {
        editor::AiChatUndo Undo(Yard.GetCommands(), Shell, Repository, Kept);
        CHECK_FALSE(Undo.PrepareReply());  // git runs beside the Editor
        WaitForWork(Undo);
        REQUIRE(Undo.PrepareReply());
        Undo.BeginReply();
        std::ofstream(File) << "the AI's";
    }
    editor::AiChatUndo Undo(Yard.GetCommands(), Shell, Repository, Kept);
    Undo.ContinueSaved();
    WaitForWork(Undo);
    REQUIRE(Undo.CanUndo());
    CHECK(Undo.ListFiles() == std::vector<std::string>{"code.txt"});
    CHECK(Undo.Undo().Problems.empty());
    CHECK(Read() == "mine");
    CHECK_FALSE(Undo.CanUndo());
}

TEST_CASE("Undoing a reply keeps what the person edited during and after it", "[editor][ai_chat][undo]") {
    test::PrefabYard Yard;
    REQUIRE(Yard.Open());
    editor::EditorShell Shell;
    editor::AiChatUndo Undo(Yard.GetCommands(), Shell, {}, {});
    const auto MoveAsChat = [&Yard](const char* Uuid, f64 X) {
        const core::Json Params{{"uuid", Uuid}, {"components", {{"Transform", {{"position", {X, 0.0, 0.0}}}}}}};
        const agent::EditSource Chat = agent::EditSource::Agent(std::string(editor::AiChatSessionId));
        REQUIRE(Yard.GetCommands().Invoke("entity_patch", Params, Chat));
    };
    const auto PlaceOf = [&Yard](const char* Uuid) {
        return Yard.GetWorld().Get<world::TransformComponent>(Yard.Find(Uuid)).Position.X;
    };
    const auto* const Post = test::PrefabYard::PostUuid;
    const auto* const FirstLamp = test::PrefabYard::FirstLampUuid;
    const auto* const SecondLamp = test::PrefabYard::SecondLampUuid;

    REQUIRE(Undo.PrepareReply());
    Undo.BeginReply();
    MoveAsChat(Post, 7.0);
    Yard.MoveTo(SecondLamp, 40.0);
    MoveAsChat(FirstLamp, 20.0);
    Undo.EndReply();
    Yard.MoveTo(SecondLamp, 41.0);

    REQUIRE(Undo.CanUndo());
    CHECK(Undo.Undo().Problems.empty());
    CHECK(PlaceOf(Post) == 0.0);
    CHECK(PlaceOf(FirstLamp) == 2.0);
    CHECK(PlaceOf(SecondLamp) == 41.0);
    CHECK_FALSE(Undo.CanUndo());

    // What the person moved on after the AI is not thrown away with the reply.
    REQUIRE(Undo.PrepareReply());
    Undo.BeginReply();
    MoveAsChat(Post, 7.0);
    Undo.EndReply();
    Yard.MoveTo(Post, 8.0);
    CHECK_FALSE(Undo.CanUndo());
    Yard.Do("edit_undo");
    CHECK(Undo.CanUndo());
}
#endif
