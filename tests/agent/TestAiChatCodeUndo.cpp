// Undo of an AI chat reply's code changes, in a git repository of its own: files the reply did not change stay.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "PrefabYard.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AiChatCodeCheckpoint.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"

using namespace plana;

namespace {

void WriteText(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    Stream << Text;
}

[[nodiscard]] std::string ReadText(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    std::stringstream Text;
    Text << Stream.rdbuf();
    return Text.str();
}

void Git(const std::filesystem::path& Directory, std::vector<std::string> Arguments) {
    Arguments.insert(
        Arguments.begin(),
        {"-c", "user.name=plana-test", "-c", "user.email=plana-test@example.invalid", "-c", "commit.gpgsign=false"}
    );
    platform::ChildProcess Process;
    const core::Result<void> Started = Process.Start(
        platform::ProcessLaunchOptions{
            .ExecutablePath = platform::FindExecutableOnPath("git"),
            .Arguments = std::move(Arguments),
        },
        Directory.string()
    );
    REQUIRE(Started);
    std::optional<i32> ExitCode;
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!ExitCode.has_value() && std::chrono::steady_clock::now() < Deadline) {
        Process.TakeOutputLines();
        Process.TakeErrorLines();
        ExitCode = Process.TryGetExitCode();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(ExitCode == 0);
}

// A repository with one committed file, level.txt. Git ignores its folder local/.
struct Repository {
    test::ScopedTemporaryDirectory Root{"plana_ai_chat_code_undo"};
    std::filesystem::path Directory = Root.Path / "repo";

    Repository() {
        if (platform::FindExecutableOnPath("git").empty()) {
            SKIP("git is not on PATH");
        }
        std::filesystem::create_directories(Directory);
        Git(Directory, {"init", "-q"});
        Git(Directory, {"config", "core.autocrlf", "false"});  // Windows machines often set it for all repositories.
        WriteText(Directory / ".gitignore", "/local/\n");
        WriteText(Directory / "level.txt", "before the reply");
        Git(Directory, {"add", "-A"});
        Git(Directory, {"commit", "-q", "-m", "base"});
    }

    [[nodiscard]] agent::AiChatCodeCheckpoint BeginReply() const {
        return test::ValueOf(agent::BeginAiChatCodeCheckpoint(Directory.string(), (Root.Path / "undo").string()));
    }
};

}  // namespace

TEST_CASE("Undo of a reply that changed .gitignore keeps the files it ignored before", "[agent][ai_chat][undo]") {
    const Repository Repo;
    WriteText(Repo.Directory / "local/model.vrm", "a bought model");
    agent::AiChatCodeCheckpoint Reply = Repo.BeginReply();
    WriteText(Repo.Directory / ".gitignore", "/build/\n");
    WriteText(Repo.Directory / "made_by_the_reply.txt", "new");
    REQUIRE(agent::FinishAiChatCodeCheckpoint(Reply));

    CHECK(agent::UndoAiChatCodeCheckpoint(Reply).Problems.empty());
    CHECK(ReadText(Repo.Directory / "local/model.vrm") == "a bought model");
    CHECK(ReadText(Repo.Directory / ".gitignore") == "/local/\n");
    CHECK_FALSE(std::filesystem::exists(Repo.Directory / "made_by_the_reply.txt"));
}

TEST_CASE("A folder that git sees as one entry is not a change of the reply", "[agent][ai_chat][undo]") {
    const Repository Repo;
    std::filesystem::create_directories(Repo.Directory / "other");
    Git(Repo.Directory / "other", {"init", "-q"});
    WriteText(Repo.Root.Path / "shared/take.bvh", "motion");
    std::error_code LinkError;  // Windows makes links only for some accounts; the nested repository is tested anyway.
    std::filesystem::create_directory_symlink(Repo.Root.Path / "shared", Repo.Directory / "linked", LinkError);

    agent::AiChatCodeCheckpoint Reply = Repo.BeginReply();
    REQUIRE(agent::FinishAiChatCodeCheckpoint(Reply));
    CHECK(Reply.Changed.empty());

    CHECK(agent::UndoAiChatCodeCheckpoint(Reply).Problems.empty());
    CHECK(std::filesystem::exists(Repo.Directory / "other/.git"));
    if (!LinkError) {
        CHECK(ReadText(Repo.Directory / "linked/take.bvh") == "motion");
    }
}

TEST_CASE("Undo keeps a committed file that the reply only took out of git", "[agent][ai_chat][undo]") {
    const Repository Repo;
    agent::AiChatCodeCheckpoint Reply = Repo.BeginReply();
    Git(Repo.Directory, {"rm", "-q", "--cached", "level.txt"});
    REQUIRE(agent::FinishAiChatCodeCheckpoint(Reply));

    CHECK(agent::UndoAiChatCodeCheckpoint(Reply).Problems.empty());
    CHECK(ReadText(Repo.Directory / "level.txt") == "before the reply");
}

TEST_CASE("Undo gives back the file from before the reply after a later commit", "[agent][ai_chat][undo]") {
    const Repository Repo;
    agent::AiChatCodeCheckpoint Reply = Repo.BeginReply();
    WriteText(Repo.Directory / "level.txt", "the AI's change");
    REQUIRE(agent::FinishAiChatCodeCheckpoint(Reply));
    Git(Repo.Directory, {"commit", "-q", "-am", "the person keeps it for now"});

    const agent::AiChatCodeUndoResult Undone = agent::UndoAiChatCodeCheckpoint(Reply);
    CHECK(Undone.Problems.empty());
    CHECK(Undone.Restored == std::vector<std::string>{"level.txt"});
    CHECK(ReadText(Repo.Directory / "level.txt") == "before the reply");
}

TEST_CASE("Undo of a reply keeps what the person saved meanwhile", "[agent][ai_chat][undo]") {
    const Repository Repo;
    agent::AiChatCodeCheckpoint Reply = Repo.BeginReply();
    const auto PersonSaves = [&](const char* Name, std::string_view Text) {
        WriteText(Repo.Directory / Name, Text);
        REQUIRE(agent::KeepPersonsFile(Reply, (Repo.Directory / Name).string()));
    };
    WriteText(Repo.Directory / "made_by_the_reply.txt", "new");
    PersonSaves("level.txt", "saved by the person");
    PersonSaves("yard.txt", "new, by the person");
    SECTION("and the reply did not change after") {}
    SECTION("and the reply changed again") {
        WriteText(Repo.Directory / "level.txt", "changed by the reply");
        WriteText(Repo.Directory / "yard.txt", "changed by the reply");
    }
    REQUIRE(agent::FinishAiChatCodeCheckpoint(Reply));

    CHECK(agent::UndoAiChatCodeCheckpoint(Reply).Problems.empty());
    CHECK(ReadText(Repo.Directory / "level.txt") == "saved by the person");
    CHECK(ReadText(Repo.Directory / "yard.txt") == "new, by the person");
    CHECK_FALSE(std::filesystem::exists(Repo.Directory / "made_by_the_reply.txt"));
}

TEST_CASE("Only what a person's command wrote counts as the person's file", "[agent][ai_chat][undo]") {
    using Yard = test::PrefabYard;
    Yard Game;
    REQUIRE(Game.Open());
    agent::EditorCommandRegistry& Commands = Game.GetCommands();
    const core::Json Move{{"uuid", Yard::PostUuid}, {"components", {{"Transform", {{"position", {1.0, 0.0, 0.0}}}}}}};
    Game.Do("entity_patch", Move);
    REQUIRE(Commands.TakeFilesWrittenByPerson().empty());
    REQUIRE(Commands.Invoke("scene_save", core::Json::MakeObject(), agent::EditSource::Agent("chat")));
    CHECK(Commands.TakeFilesWrittenByPerson().empty());
    Game.Do("scene_save");
    CHECK(Commands.TakeFilesWrittenByPerson().size() == 1u);
    CHECK(Commands.TakeFilesWrittenByPerson().empty());
}

#if defined(__linux__)
TEST_CASE("What a reply's undo needs is on disk when writing it worked", "[agent][ai_chat][undo]") {
    const test::ScopedTemporaryDirectory Folder("plana_checkpoints_written");
    const std::filesystem::path File = Folder.Path / "checkpoints.json";
    // Opens like a file and has no room, like a full disk.
    std::filesystem::create_symlink("/dev/full", File);
    const core::Result<void> Written = agent::WriteAiChatCodeCheckpoints(Folder.Path.string(), {{.HeadBefore = "abc"}});
    INFO(test::WhyFailed(Written));
    // Reading /dev/full never ends.
    CHECK(Written.has_value() == (std::filesystem::is_regular_file(File) && ReadText(File).contains("abc")));
}
#endif
