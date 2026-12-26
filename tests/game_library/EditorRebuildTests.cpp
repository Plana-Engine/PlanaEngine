// The Editor AI chat's Undo button and engine_rebuild_restart, which change files, build and start the engine again in
// the repository the running program is in. Each test therefore runs this program once more inside a small repository
// made for it, so nothing here can touch the real one.

#include <catch2/catch_test_macros.hpp>
#include <catch2/interfaces/catch_interfaces_capture.hpp>

#if defined(PLANA_BUILD_EDITOR)

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/editor/EditorApp.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/platform/Process.h"
#include "plana/runtime/GameLibrary.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

namespace fs = std::filesystem;

constexpr std::string_view GameScene = "game://scenes/horror_sample.scene.json";
constexpr std::string_view RepositoryMarker = "made_for_a_test.txt";

[[nodiscard]] fs::path OwnExecutable() {
    return platform::Utf8ToPath(platform::GetCurrentExecutablePath());
}

void WriteText(const fs::path& Path, std::string_view Text) {
    fs::create_directories(Path.parent_path());
    std::ofstream(Path, std::ios::binary | std::ios::trunc) << Text;
}

[[nodiscard]] std::string ReadText(const fs::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    return {std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
}

[[nodiscard]] core::Json ReadJson(const fs::path& Path) {
    return core::Json::Parse(ReadText(Path)).value_or(core::Json());
}

// The program's text and exit code.
struct ProgramRun {
    std::string Output;
    std::optional<i32> ExitCode;
};

[[nodiscard]] ProgramRun RunProgram(
    const std::string& Program,
    std::vector<std::string> Arguments,
    const fs::path& WorkingDirectory
) {
    platform::ChildProcess Process;
    const core::Result<void> Started = Process.Start(
        {.ExecutablePath = Program, .Arguments = std::move(Arguments)},
        platform::PathToUtf8(WorkingDirectory)
    );
    REQUIRE(Started);
    ProgramRun Run;
    const auto TakeLines = [&] {
        for (const std::vector<std::string>& Lines : {Process.TakeOutputLines(), Process.TakeErrorLines()}) {
            for (const std::string& Line : Lines) {
                Run.Output += Line + "\n";
            }
        }
    };
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    while (!Run.ExitCode.has_value() && std::chrono::steady_clock::now() < Deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        Run.ExitCode = Process.TryGetExitCode();
        TakeLines();
    }
    return Run;
}

void Git(const fs::path& Repository, std::initializer_list<std::string> Arguments) {
    std::vector<std::string> All =
        {"-c", "user.name=plana-test", "-c", "user.email=plana-test@example.invalid", "-c", "commit.gpgsign=false"};
    All.insert(All.end(), Arguments);
    const ProgramRun Run = RunProgram(platform::FindExecutableOnPath("git"), std::move(All), Repository);
    INFO(Run.Output);
    REQUIRE(Run.ExitCode == std::optional<i32>(0));
}

// What the "build" of the test repository does.
void WriteBuildStep(const fs::path& Repository, std::string_view Step) {
    WriteText(Repository / "build_step.cmake", Step);
}

// Programs and libraries are hundreds of megabytes: a second name for the file, where the disk allows it.
void LinkOrCopy(const fs::path& From, const fs::path& To) {
    std::error_code Error;
    fs::create_hard_link(From, To, Error);
    if (Error) {
        fs::copy_file(From, To);
    }
}

// The program with its game library and the other libraries beside it.
void PutProgramInto(const fs::path& Bin) {
    const fs::path Program = OwnExecutable();
    fs::create_directories(Bin);
    for (const fs::directory_entry& Entry : fs::directory_iterator(Program.parent_path())) {
        const std::string Name = platform::PathToUtf8(Entry.path().filename());
        const bool IsOtherProgram =
            Name.starts_with("plana_") && Entry.path() != Program && Name != PLANA_TEST_GAME_LIBRARY;
        if (Entry.is_regular_file() && !IsOtherProgram && Name != "plana" && Name != "plana.exe") {
            LinkOrCopy(Entry.path(), Bin / Entry.path().filename());
        }
    }
}

void MakeRepository(const fs::path& Repository) {
    fs::create_directories(Repository);
    WriteText(Repository / RepositoryMarker, "tests/game_library/EditorRebuildTests.cpp\n");
    WriteText(Repository / "AGENTS.md", "test\n");
    WriteText(Repository / "CMakePresets.json", "{}\n");
    WriteText(Repository / ".gitignore", "/build/\n");
    // As in the real repository; without it Git for Windows restores files with CRLF.
    WriteText(Repository / ".gitattributes", "* text=auto eol=lf\n");
    WriteText(Repository / "notes.txt", "before\n");
    WriteText(Repository / "engine" / "Code.cpp", "int Value = 1;\n");
    const std::string Target = platform::PathToUtf8(OwnExecutable().stem());
    WriteText(
        Repository / "CMakeLists.txt",
        std::format(
            "cmake_minimum_required(VERSION 3.28)\nproject(rebuild NONE)\nadd_custom_target(plana_cli)\n"
            "include(\"{}/cmake/RebuildCommand.cmake\")\n"
            "add_custom_target({} COMMAND ${{CMAKE_COMMAND}} -P ${{CMAKE_SOURCE_DIR}}/build_step.cmake)\n",
            test::GetContentDirectory().parent_path().generic_string(),
            Target
        )
    );
    WriteBuildStep(Repository, "message(STATUS built)\n");

    const ProgramRun Configured = RunProgram(
        PLANA_TEST_CMAKE_COMMAND,
        {"-S",
         platform::PathToUtf8(Repository),
         "-B",
         platform::PathToUtf8(Repository / "build"),
         "-G",
         PLANA_TEST_CMAKE_GENERATOR,
         std::string("-DCMAKE_MAKE_PROGRAM=") + PLANA_TEST_CMAKE_MAKE_PROGRAM},
        Repository
    );
    INFO(Configured.Output);
    REQUIRE(Configured.ExitCode == std::optional<i32>(0));
    PutProgramInto(Repository / "build" / "bin");
    Git(Repository, {"init", "-q"});
    Git(Repository, {"add", "-A"});
    Git(Repository, {"commit", "-q", "-m", "base"});
}

// Runs Test with this program inside a repository of its own; the outer run makes the repository and starts the inner.
void RunInOwnRepository(const std::function<void(const fs::path& Repository)>& Test) {
    const fs::path Own = OwnExecutable().parent_path().parent_path().parent_path();
    if (fs::exists(Own / RepositoryMarker)) {
        Test(Own);
        return;
    }
    if (platform::FindExecutableOnPath("git").empty()) {
        SKIP("git is not on PATH");
    }
    struct RemovedAtEnd {
        fs::path Path;
        ~RemovedAtEnd() {
            std::error_code Ignored;
            fs::remove_all(Path, Ignored);
        }
        explicit RemovedAtEnd(fs::path InPath)
            : Path(std::move(InPath)) {}
        RemovedAtEnd(const RemovedAtEnd&) = delete;
        RemovedAtEnd& operator=(const RemovedAtEnd&) = delete;
    };
    // Beside the program's folder, on the same disk. Each test has a folder of its own, because Windows does not remove
    // a program that is still ending.
    static u32 MadeRepositories = 0;
    const RemovedAtEnd Repository(
        OwnExecutable().parent_path().parent_path() /
        std::format("editor_rebuild_{}_{}", platform::GetCurrentProcessIdentifier(), ++MadeRepositories)
    );
    MakeRepository(Repository.Path);
    const ProgramRun Inner = RunProgram(
        platform::PathToUtf8(Repository.Path / "build" / "bin" / OwnExecutable().filename()),
        {Catch::getResultCapture().getCurrentTestName()},
        Repository.Path
    );
    INFO(Inner.Output);
    CHECK(Inner.ExitCode == std::optional<i32>(0));
}

[[nodiscard]] runtime::GameLibrary LoadGameLibrary() {
    core::Result<runtime::GameLibrary> Loaded = runtime::GameLibrary::Load(PLANA_TEST_GAME_LIBRARY);
    REQUIRE(Loaded);
    return *std::move(Loaded);
}

// The program the Editor starts to take its place is this one: it only writes down how it was started.
constexpr std::string_view NextEditorFile = "next_editor.json";

[[nodiscard]] std::string FindArgument(const std::vector<std::string>& Arguments, std::string_view Flag) {
    const auto Found = std::ranges::find(Arguments, Flag);
    return Found != Arguments.end() && Found + 1 != Arguments.end() ? *(Found + 1) : std::string();
}

bool WriteDownIfNextEditor() noexcept {
    const std::vector<std::string> Arguments = platform::GetCurrentProcessArguments();
    if (!std::ranges::contains(Arguments, "--after-restart")) {
        return false;
    }
    const core::Json Next{
        {"process", platform::GetCurrentProcessIdentifier()},
        {"executable", platform::GetCurrentExecutablePath()},
        {"after_restart", FindArgument(Arguments, "--after-restart")},
        {"scene", FindArgument(Arguments, "--scene")},
    };
    const fs::path File = platform::Utf8ToPath(FindArgument(Arguments, "--ai-chat-dir")) / NextEditorFile;
    fs::path Unfinished = File;
    Unfinished += ".part";
    WriteText(Unfinished, core::ToCompactJsonText(Next));
    fs::rename(Unfinished, File);
    std::_Exit(0);
}

[[maybe_unused]] const bool IsNextEditor = WriteDownIfNextEditor();

// The Editor with its game in a DLL and an AI that writes down what it is told.
class GameEditor {
public:
    explicit GameEditor(const fs::path& InRepository, bool TakesGameLibrary = true)
        : StateDirectory(InRepository / "build" / "ai_chat")
        , Library(LoadGameLibrary()) {
        const core::Json Agent{
            {"id", "claude"},
            {"commands",
             core::Json::MakeArray({std::vector<std::string>{
                 PLANA_TEST_FAKE_ACP_AGENT_PATH,
                 "--system-prompt",
                 "--log",
                 platform::PathToUtf8(GetAiLog())
             }})},
        };
        WriteText(
            StateDirectory / "agents.json",
            core::ToCompactJsonText(core::Json{{"agents", core::Json::MakeArray({Agent})}})
        );
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-editor-rebuild-test", GameScene);
        Config.GameContentRootDirectory =
            (test::GetContentDirectory().parent_path() / "games" / "horror_sample" / "content").string();
        Config.SaveDirectory = (StateDirectory / "saves").string();
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        REQUIRE(Engine.Initialize(Config, &Library.GetModule()));
        REQUIRE(Session.Initialize(
            Commands,
            editor::EditorConfig{
                .ConnectAiChatAtStart = true,
                .StartPaused = true,
                .AiChatStateDirectory = platform::PathToUtf8(StateDirectory),
                .EditorExecutablePath = "missing_editor",
                .GameLibrary = TakesGameLibrary ? &Library : nullptr,
            }
        ));
        StepUntil("the AI is connected", [this] {
            return Session.IsAiChatConnected();
        });
        Step(2);
    }

    ~GameEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    GameEditor(const GameEditor&) = delete;
    GameEditor& operator=(const GameEditor&) = delete;

    void Step(u32 Frames = 1) {
        const u64 Stepped = Engine.StepFrames(Frames);
        REQUIRE((Stepped == Frames || Engine.GetPlatform().ShouldQuit()));
    }

    void StepUntil(std::string_view What, const std::function<bool()>& IsDone) {
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
        while (!IsDone() && std::chrono::steady_clock::now() < Deadline) {
            Step();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        INFO(What << "\nthe AI was told:\n" << ReadAiLog());
        REQUIRE(IsDone());
    }

    void PressAndRelease(std::string_view Node) {
        const ui::UiNodeRect Rect = test::ValueOf(Session.FindShellNode(Node));
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = Rect.MinPixels + (Rect.SizePixels * 0.5f);
            Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            Step();
        }
    }

    void Click(std::string_view Node) {
        PressAndRelease(Node);
        Step(2);
    }

    void Say(std::string_view Text) {
        Click("chat_input");
        Engine.GetPlatform().InjectTextInput(std::string(Text));
        Engine.GetPlatform().InjectTextEditKey(platform::KeyCode::Enter);
        Step(2);
    }

    // A reply of the AI that lasts while DuringReply runs.
    void LetTheAiWork(const std::function<void()>& DuringReply) {
        const usize Before = ReadAiLog().size();
        Say("wait here");
        WaitUntilTold("wait here", Before);
        DuringReply();
        Click("chat_button");  // Stop
        WaitUntilTold("session/cancel", Before);
    }

    // git looks for the files a reply changed beside the Editor.
    void WaitUntilUndoKnows(std::string_view File) {
        StepUntil(std::format("the Undo button knows '{}'", File), [&] {
            return ReadText(StateDirectory / "undo" / "checkpoints.json").contains(File);
        });
        Step(2);
    }

    core::Json AsAi(std::string_view Command, const core::Json& Parameters) {
        return test::ValueOf(Commands.Invoke(Command, Parameters, agent::EditSource::Agent("ai_chat")));
    }

    // The place in what the AI was told, behind Text.
    usize WaitUntilTold(std::string_view Text, usize From = 0) {
        usize Found = std::string::npos;
        StepUntil(std::format("the AI is told '{}'", Text), [&] {
            Found = ReadAiLog().find(Text, From);
            return Found != std::string::npos;
        });
        return Found + Text.size();
    }

    [[nodiscard]] std::string ReadAiLog() const {
        return ReadText(GetAiLog());
    }

    [[nodiscard]] fs::path GetAiLog() const {
        return StateDirectory / "ai.log";
    }

    [[nodiscard]] world::EntityId Find(std::string_view Name) {
        return Engine.GetWorld().FindEntityByName(Name);
    }

    void OpenDoor() {
        REQUIRE(Engine.EditEntityComponents(Find("LobbyDoor"), {{"Door", {{"open", true}}}}, core::FieldFilter::All));
        Step();
    }

    [[nodiscard]] bool IsDoorOpen() {
        return Engine.GetWorld().SerializeEntity(
                   Find("LobbyDoor"),
                   core::FieldFilter::All
               )["components"]["Door"]["open"] == true;
    }

    // How the Editor started the next one before it quit.
    [[nodiscard]] core::Json WaitForNextEditor() {
        StepUntil("the Editor quits", [this] {
            return Engine.GetPlatform().ShouldQuit();
        });
        const fs::path File = StateDirectory / NextEditorFile;
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::minutes(1);
        while (!fs::exists(File) && std::chrono::steady_clock::now() < Deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        REQUIRE(fs::exists(File));
        const core::Json Next = ReadJson(File);
        fs::remove(File);
        CHECK(platform::WaitForProcessExit(test::ValueOf(Next["process"].AsU32()), std::chrono::minutes(1)));
        CHECK(fs::equivalent(platform::Utf8ToPath(Next.StringOr("executable")), OwnExecutable()));
        return Next;
    }

    fs::path StateDirectory;
    runtime::GameLibrary Library;
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
};

}  // namespace

TEST_CASE(
    "The Editor swaps rebuilt game code into the running scene and tells the AI",
    "[editor][ai_chat][game_library]"
) {
    RunInOwnRepository([](const fs::path& Repository) {
        GameEditor Editor(Repository);
        Editor.OpenDoor();
        const core::Uuid Door = Editor.Engine.GetWorld().GetUuid(Editor.Find("LobbyDoor"));
        Editor.Session.SelectEntity(Editor.Find("LobbyDoor"));
        const gameplay::IGameModule* const OldModule = Editor.Engine.TryGetGameModule();

        // A build that fails leaves the game as it is.
        WriteBuildStep(Repository, "message(FATAL_ERROR \"Code.cpp: no such type\")\n");
        Editor.AsAi("engine_rebuild_restart", core::Json::MakeObject());
        const usize AfterFailure = Editor.WaitUntilTold("The rebuild FAILED");
        CHECK(Editor.ReadAiLog().contains("Code.cpp: no such type"));
        CHECK(Editor.Engine.TryGetGameModule() == OldModule);

        WriteBuildStep(Repository, "message(STATUS built)\n");
        Editor.AsAi("engine_rebuild_restart", core::Json::MakeObject());
        Editor.WaitUntilTold("took over the new game code without a restart; everything carried over", AfterFailure);
        CHECK(Editor.Engine.TryGetGameModule() != OldModule);
        CHECK(Editor.Engine.TryGetGameModule() == &Editor.Library.GetModule());
        CHECK(Editor.IsDoorOpen());
        const world::EntityId Selected = Editor.Session.GetSelectedEntity();
        REQUIRE(Editor.Engine.GetWorld().IsAlive(Selected));
        CHECK(Editor.Engine.GetWorld().GetUuid(Selected) == Door);
        CHECK_FALSE(Editor.Engine.GetPlatform().ShouldQuit());

        // A library that cannot be loaded: the old code goes on.
        const gameplay::IGameModule* const Current = Editor.Engine.TryGetGameModule();
        fs::remove(OwnExecutable().parent_path() / PLANA_TEST_GAME_LIBRARY);
        Editor.AsAi("engine_rebuild_restart", core::Json::MakeObject());
        Editor.WaitUntilTold("could NOT take over the new game code");
        CHECK(Editor.Engine.TryGetGameModule() == Current);
        CHECK(Editor.IsDoorOpen());
    });
}

TEST_CASE("The Editor restarts for new engine code and goes on where the game was", "[editor][ai_chat][game_library]") {
    RunInOwnRepository([](const fs::path& Repository) {
        fs::path StateDirectory;
        {
            GameEditor Editor(Repository, false);
            StateDirectory = Editor.StateDirectory;
            Editor.OpenDoor();
            Editor.AsAi("engine_rebuild_restart", core::Json::MakeObject());
            const core::Json Next = Editor.WaitForNextEditor();
            CHECK(Next.StringOr("after_restart") == std::to_string(platform::GetCurrentProcessIdentifier()));
            CHECK(ReadText(StateDirectory / "rebuild.log").contains("built"));
            const core::Json Restart = ReadJson(StateDirectory / "restart.json");
            CHECK(Restart.StringOr("scene_path") == GameScene);
            CHECK(fs::exists(platform::Utf8ToPath(Restart.StringOr("fast_restart_path"))));
        }

        GameEditor Restarted(Repository, false);
        Restarted.WaitUntilTold("where the game was; everything carried over");
        CHECK(Restarted.IsDoorOpen());
        CHECK_FALSE(fs::exists(StateDirectory / "fast_restart.json"));

        // A fresh restart starts the scene from its file.
        Restarted.AsAi("engine_rebuild_restart", {{"fresh", true}});
        const core::Json Next = Restarted.WaitForNextEditor();
        CHECK(ReadJson(StateDirectory / "restart.json").StringOr("fast_restart_path").empty());
        CHECK(Next.StringOr("scene") == GameScene);
    });
}

TEST_CASE("The AI chat's Undo button takes back the last reply only", "[editor][ai_chat][undo][game_library]") {
    RunInOwnRepository([](const fs::path& Repository) {
        GameEditor Editor(Repository, false);
        Editor.LetTheAiWork([&] {
            Editor.AsAi("entity_spawn", {{"name", "FirstReply"}});
        });
        Editor.LetTheAiWork([&] {
            Editor.AsAi("entity_spawn", {{"name", "SecondReply"}});
            WriteText(Repository / "notes.txt", "changed by the AI\n");
            WriteText(Repository / "added.txt", "added by the AI\n");
        });
        Editor.WaitUntilUndoKnows("notes.txt");

        // Files change only after a yes.
        Editor.Click("chat_undo");
        CHECK(ReadText(Repository / "notes.txt") == "changed by the AI\n");
        Editor.Click("dialog_confirm");
        CHECK_FALSE(Editor.Find("SecondReply").IsValid());
        CHECK(Editor.Find("FirstReply").IsValid());
        CHECK(ReadText(Repository / "notes.txt") == "before\n");
        CHECK_FALSE(fs::exists(Repository / "added.txt"));
        const usize Before = Editor.ReadAiLog().size();
        Editor.Say("go on");
        Editor.WaitUntilTold("the person undid your previous reply", Before);

        // C++ files put back need a build: the Editor restarts, and the AI hears of the undo afterwards.
        Editor.LetTheAiWork([&] {
            WriteText(Repository / "engine" / "Code.cpp", "int Value = 2;\n");
        });
        Editor.WaitUntilUndoKnows("Code.cpp");
        Editor.Click("chat_undo");
        Editor.PressAndRelease("dialog_confirm");
        CHECK_FALSE(Editor.WaitForNextEditor().IsNull());
        CHECK(ReadText(Repository / "engine" / "Code.cpp") == "int Value = 1;\n");
        CHECK(ReadText(Editor.StateDirectory / "undo" / "pending_notice.txt")
                  .contains("the person undid your previous reply"));
    });
}

#endif
