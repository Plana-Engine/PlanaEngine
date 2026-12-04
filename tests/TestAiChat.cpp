#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/agent/AiChatRestart.h"
#include "plana/agent/AiChatSession.h"
#include "plana/platform/ChildProcess.h"

// tests/CMakeLists.txt passes the built fake CLI's path; the fallback only serves tools that parse this file alone.
#if !defined(PLANA_TEST_FAKE_CLAUDE_PATH)
#define PLANA_TEST_FAKE_CLAUDE_PATH "plana_test_fake_claude"
#endif
#if !defined(PLANA_TEST_CONTENT_DIR)
#define PLANA_TEST_CONTENT_DIR "content"
#endif

namespace {

using plana::agent::AiChatEntry;
using plana::agent::AiChatEntryKind;

// Polls until Condition holds or about 15 seconds pass (CI machines can be slow to start a process).
bool PollUntil(plana::agent::AiChatSession& Session, const std::function<bool()>& Condition) {
    for (int Attempt = 0; Attempt < 1500; ++Attempt) {
        (void)Session.Poll();
        if (Condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

std::vector<AiChatEntry> EntriesOfKind(const plana::agent::AiChatSession& Session, AiChatEntryKind Kind) {
    std::vector<AiChatEntry> Matches;
    std::ranges::copy_if(Session.GetEntries(), std::back_inserter(Matches), [Kind](const AiChatEntry& Entry) {
        return Entry.Kind == Kind;
    });
    return Matches;
}

plana::agent::AiChatConfig MakeFakeConfig() {
    plana::agent::AiChatConfig Config;
    Config.ExecutablePath = PLANA_TEST_FAKE_CLAUDE_PATH;
    return Config;
}

}  // namespace

TEST_CASE("AI chat launch arguments use stream-json and keep the variadic tool list last", "[agent][ai_chat]") {
    plana::agent::AiChatConfig Config;
    Config.ExecutablePath = "claude";
    Config.McpConfigPath = "build/ai_chat/mcp_config.json";
    Config.ResumeSessionId = "session-123";
    Config.AppendSystemPrompt = "Be brief.";
    Config.AllowedTools = {"mcp__plana", "Read"};

    const plana::platform::ProcessLaunchRequest Request = plana::agent::BuildAiChatLaunchRequest(Config);
    const std::vector<std::string>& Arguments = Request.Arguments;
    const auto ValueAfter = [&](const std::string& Flag) {
        const auto Found = std::ranges::find(Arguments, Flag);
        return (Found != Arguments.end() && std::next(Found) != Arguments.end()) ? *std::next(Found) : std::string{};
    };

    CHECK(Request.ExecutablePath == "claude");
    CHECK(Arguments.front() == "-p");
    CHECK(ValueAfter("--input-format") == "stream-json");
    CHECK(ValueAfter("--output-format") == "stream-json");
    CHECK(std::ranges::find(Arguments, "--include-partial-messages") != Arguments.end());
    CHECK(ValueAfter("--mcp-config") == "build/ai_chat/mcp_config.json");
    CHECK(ValueAfter("--resume") == "session-123");
    CHECK(ValueAfter("--permission-mode") == "acceptEdits");
    CHECK(ValueAfter("--append-system-prompt") == "Be brief.");
    REQUIRE(Arguments.size() >= 3u);
    CHECK(Arguments[Arguments.size() - 3u] == "--allowedTools");
    CHECK(Arguments[Arguments.size() - 2u] == "mcp__plana");
    CHECK(Arguments.back() == "Read");

    Config.ResumeSessionId.clear();
    const plana::platform::ProcessLaunchRequest Fresh = plana::agent::BuildAiChatLaunchRequest(Config);
    CHECK(std::ranges::find(Fresh.Arguments, "--resume") == Fresh.Arguments.end());
}

TEST_CASE("AI chat MCP config starts the engine's remote MCP bridge", "[agent][ai_chat]") {
    const std::filesystem::path Path = plana::test::MakeUniqueTemporaryPath("ai_chat_mcp_config", ".json");
    std::string Error;
    REQUIRE(plana::agent::WriteAiChatMcpConfig(Path.string(), "C:/Plana/bin/plana.exe", 45123, Error));

    std::ifstream Stream(Path);
    std::stringstream Text;
    Text << Stream.rdbuf();
    Stream.close();
    std::filesystem::remove(Path);

    const nlohmann::json Root = nlohmann::json::parse(Text.str());
    const nlohmann::json& Server = Root["mcpServers"]["plana"];
    CHECK(Server["command"] == "C:/Plana/bin/plana.exe");
    CHECK(Server["args"] == nlohmann::json::array({"--mcp", "--connect-port", "45123"}));
}

TEST_CASE("AI chat turns stream-json output into chat entries", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    Session.ApplyOutputLine(
        R"({"type":"system","subtype":"init","session_id":"abc","model":"m1","mcp_servers":[{"name":"plana","status":"failed"}]})"
    );
    CHECK(Session.GetSessionId() == "abc");
    CHECK(Session.GetModel() == "m1");
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::Error).size() == 1u);

    // Streamed deltas grow one entry; the full message then replaces its text instead of adding a second one.
    Session.ApplyOutputLine(
        R"({"type":"stream_event","event":{"type":"content_block_delta","delta":{"type":"text_delta","text":"안녕"}}})"
    );
    Session.ApplyOutputLine(
        R"({"type":"stream_event","event":{"type":"content_block_delta","delta":{"type":"text_delta","text":"하세요"}}})"
    );
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::Assistant).size() == 1u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant)[0].Text == "안녕하세요");
    Session.ApplyOutputLine(R"({"type":"assistant","message":{"content":[{"type":"text","text":"안녕하세요!"}]}})");
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::Assistant).size() == 1u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant)[0].Text == "안녕하세요!");

    Session.ApplyOutputLine(
        R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"t9","name":"mcp__plana__entity_patch","input":{"uuid":"u"}}]}})"
    );
    Session.ApplyOutputLine(
        R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"t9","is_error":true,"content":"no such entity"}]}})"
    );
    const std::vector<AiChatEntry> Calls = EntriesOfKind(Session, AiChatEntryKind::ToolCall);
    REQUIRE(Calls.size() == 1u);
    CHECK(Calls[0].Text == "engine: entity_patch");
    CHECK(Calls[0].Detail == R"({"uuid":"u"})");
    const std::vector<AiChatEntry> Results = EntriesOfKind(Session, AiChatEntryKind::ToolResult);
    REQUIRE(Results.size() == 1u);
    CHECK(Results[0].Text == "engine: entity_patch");
    CHECK(Results[0].IsError);
    CHECK(Results[0].Detail == "no such entity");

    Session.ApplyOutputLine(R"({"type":"result","subtype":"error_max_turns","is_error":true,"session_id":"abc"})");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Error).back().Text == "error_max_turns");

    Session.ApplyOutputLine("not json at all");
    CHECK(Session.GetEntries().back().Kind == AiChatEntryKind::Status);
}

TEST_CASE("AI chat talks to a CLI process over stdin and stdout", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    std::string Error;
    REQUIRE(Session.Start(MakeFakeConfig(), Error));
    REQUIRE(PollUntil(Session, [&] {
        return !Session.GetSessionId().empty() && Session.GetModel() == "fake-model";
    }));

    REQUIRE(Session.Send("블럭을 쌓아 줘", "[DevTools] scene=engine://scenes/a.scene.json"));
    CHECK(Session.IsBusy());
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));

    const std::vector<AiChatEntry> Users = EntriesOfKind(Session, AiChatEntryKind::User);
    REQUIRE(Users.size() == 1u);
    CHECK(Users[0].Text == "블럭을 쌓아 줘");  // the context header goes to the AI only
    const std::vector<AiChatEntry> Replies = EntriesOfKind(Session, AiChatEntryKind::Assistant);
    REQUIRE(Replies.size() == 1u);
    CHECK(Replies[0].Text == "Echo: [DevTools] scene=engine://scenes/a.scene.json\n\n블럭을 쌓아 줘");
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::ToolCall).size() == 1u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::ToolCall)[0].Text == "engine: world_query");
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::ToolResult).size() == 1u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::ToolResult)[0].Detail == R"({"entity_count": 3})");
    CHECK(Session.GetSessionId() == "fake-session");

    // Stop button: the interrupt request ends a turn that would otherwise never finish.
    REQUIRE(Session.Send("wait for me"));
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsBusy();
    }));
    Session.Interrupt();
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(Session.GetEntries().back().Kind == AiChatEntryKind::Status);
    CHECK(Session.GetEntries().back().Text == "Stopped");

    // The CLI exiting is reported and the session stops.
    REQUIRE(Session.Send("exit"));
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsRunning();
    }));
    CHECK(Session.GetEntries().back().Text.find("exited (code 3)") != std::string::npos);
    CHECK_FALSE(Session.Send("anyone there?"));
}

TEST_CASE("AI chat asks the person before a tool outside the allowed list runs", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    std::string Error;
    REQUIRE(Session.Start(MakeFakeConfig(), Error));

    REQUIRE(Session.Send("ask before running"));
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsWaitingForPermission();
    }));
    std::vector<AiChatEntry> Requests = EntriesOfKind(Session, AiChatEntryKind::PermissionRequest);
    REQUIRE(Requests.size() == 1u);
    CHECK(Requests[0].Text == "Bash");
    CHECK(Requests[0].Detail == "Say hi\necho hi");
    CHECK(Session.IsBusy());

    const auto IndexOfLastRequest = [&] {
        const std::vector<AiChatEntry>& Entries = Session.GetEntries();
        for (std::size_t Index = Entries.size(); Index > 0; --Index) {
            if (Entries[Index - 1u].Kind == AiChatEntryKind::PermissionRequest) {
                return Index - 1u;
            }
        }
        return Entries.size();
    };
    Session.AnswerPermission(IndexOfLastRequest(), true);
    CHECK_FALSE(Session.IsWaitingForPermission());
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(EntriesOfKind(Session, AiChatEntryKind::PermissionRequest)[0].Allowed);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Error).empty());  // allowed: the turn succeeded

    REQUIRE(Session.Send("ask again"));
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsWaitingForPermission();
    }));
    Session.AnswerPermission(IndexOfLastRequest(), false);
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    Requests = EntriesOfKind(Session, AiChatEntryKind::PermissionRequest);
    REQUIRE(Requests.size() == 2u);
    CHECK(Requests[1].Answered);
    CHECK_FALSE(Requests[1].Allowed);
    REQUIRE_FALSE(EntriesOfKind(Session, AiChatEntryKind::Error).empty());
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Error).back().Text.starts_with("denied: The person denied"));
}

TEST_CASE("AI chat explains how to install Claude Code when the CLI is missing", "[agent][ai_chat]") {
    plana::agent::AiChatConfig Config;
    Config.ExecutablePath = "plana_no_such_claude_cli";
    plana::agent::AiChatSession Session;
    std::string Error;
    CHECK_FALSE(Session.Start(Config, Error));
    CHECK(Error.find("claude.com/claude-code") != std::string::npos);
    CHECK_FALSE(Session.IsRunning());
    REQUIRE_FALSE(Session.GetEntries().empty());
    CHECK(Session.GetEntries().back().Kind == AiChatEntryKind::Error);
}

TEST_CASE("Child process can be killed while it waits for input", "[platform][ai_chat]") {
    plana::platform::ChildProcess Process;
    std::string Error;
    REQUIRE(Process.Start({.ExecutablePath = PLANA_TEST_FAKE_CLAUDE_PATH, .Arguments = {}}, {}, Error));
    CHECK(Process.IsRunning());
    Process.Terminate();
    CHECK_FALSE(Process.IsRunning());
    CHECK_FALSE(Process.WriteLine("{}"));
}

TEST_CASE("AI chat restart keeps the arguments but reopens the current scene", "[agent][ai_chat]") {
    using plana::agent::ReplaceSceneArgument;
    CHECK(
        ReplaceSceneArgument(
            {"--devtools", "--scene", "old.scene.json", "--maximized"},
            "game://scenes/new.scene.json"
        ) == std::vector<std::string>{"--devtools", "--maximized", "--scene", "game://scenes/new.scene.json"}
    );
    CHECK(ReplaceSceneArgument({"--scene", "old.scene.json"}, "") == std::vector<std::string>{});
    CHECK(ReplaceSceneArgument({}, "a.scene.json") == std::vector<std::string>{"--scene", "a.scene.json"});

    CHECK(plana::agent::RebuildTargetsForExecutable("plana") == std::vector<std::string>{"plana_cli"});
    CHECK(
        plana::agent::RebuildTargetsForExecutable("third_person_sample") ==
        std::vector<std::string>{"third_person_sample", "plana_cli"}
    );

    const std::filesystem::path BuildTree = plana::test::MakeUniqueTemporaryPath("ai_chat_build_tree");
    std::filesystem::create_directories(BuildTree / "bin");
    std::ofstream(BuildTree / "CMakeCache.txt") << "# cache\n";
    CHECK(std::filesystem::path(plana::agent::FindBuildDirectory((BuildTree / "bin").string())) == BuildTree);
    std::filesystem::remove_all(BuildTree);
}

TEST_CASE("AI chat restart result reaches the restarted engine once", "[agent][ai_chat]") {
    const std::filesystem::path Directory = plana::test::MakeUniqueTemporaryPath("ai_chat_restart");
    std::filesystem::create_directories(Directory);
    plana::agent::AiChatRestartPlan Plan;
    Plan.Executable = "C:/Plana Engine/bin/third_person_sample.exe";
    Plan.Arguments = {"--devtools", "--scene", "game://scenes/a b.scene.json"};
    Plan.ScenePath = "game://scenes/a b.scene.json";
    Plan.LogPath = (Directory / "rebuild.log").string();
    Plan.ResultPath = (Directory / "restart_result.json").string();
    const std::string PlanPath = (Directory / "restart_plan.json").string();
    std::string Error;
    REQUIRE(plana::agent::WriteAiChatRestartPlan(PlanPath, Plan, Error));

    std::ifstream PlanStream(PlanPath);
    const nlohmann::json Written = nlohmann::json::parse(PlanStream);
    PlanStream.close();
    CHECK(Written["argument_line"] == R"(--devtools --scene "game://scenes/a b.scene.json")");
    CHECK(Written["arguments"].size() == 3u);

    // No result yet (the script has not run): nothing to report.
    CHECK_FALSE(plana::agent::TakeAiChatRestartResult(PlanPath).has_value());

    std::ofstream(Plan.LogPath) << "[1/2] Building\nGameModule.cpp(12): error C2065: 'Speed': undeclared identifier\n";
    std::ofstream(Plan.ResultPath) << R"({"build_exit_code": 1})";
    const std::optional<plana::agent::AiChatRestartInfo> Taken = plana::agent::TakeAiChatRestartResult(PlanPath);
    REQUIRE(Taken.has_value());
    const plana::agent::AiChatRestartInfo Info = Taken.value_or(plana::agent::AiChatRestartInfo{});
    CHECK(Info.BuildExitCode == 1);
    CHECK(Info.ScenePath == "game://scenes/a b.scene.json");
    CHECK(Info.BuildLogTail.find("error C2065") != std::string::npos);
    const std::string Message = plana::agent::BuildAiChatRestartMessage(Info);
    CHECK(Message.find("FAILED") != std::string::npos);
    CHECK(Message.find("error C2065") != std::string::npos);
    CHECK_FALSE(plana::agent::TakeAiChatRestartResult(PlanPath).has_value());  // taken once

    const std::string Success =
        plana::agent::BuildAiChatRestartMessage({.BuildExitCode = 0, .ScenePath = "s.json", .BuildLogTail = {}});
    CHECK(Success.find("succeeded") != std::string::npos);
    std::filesystem::remove_all(Directory);
}

#if !defined(_WIN32)
TEST_CASE("Rebuild and restart script builds, records the result and starts the engine again", "[agent][ai_chat]") {
    const std::filesystem::path RepositoryRoot = std::filesystem::path(PLANA_TEST_CONTENT_DIR).parent_path();
    const std::filesystem::path Directory = plana::test::MakeUniqueTemporaryPath("ai_chat_restart_script");
    std::filesystem::create_directories(Directory);
    const std::filesystem::path Marker = Directory / "restarted.txt";

    plana::agent::AiChatRestartPlan Plan;
    Plan.WaitProcessId = 0;
    Plan.BuildDirectory = Directory.string();
    Plan.Targets = {"plana_cli"};
    Plan.Executable = "/bin/sh";
    Plan.Arguments = {"-c", "echo restarted > \"$0\"", Marker.string()};
    Plan.WorkingDirectory = Directory.string();
    Plan.LogPath = (Directory / "rebuild.log").string();
    Plan.ResultPath = (Directory / "restart_result.json").string();
    const std::string PlanPath = (Directory / "restart_plan.json").string();
    std::string Error;
    REQUIRE(plana::agent::WriteAiChatRestartPlan(PlanPath, Plan, Error));

    // A failing stand-in build: the script must still record the result and start the executable.
    REQUIRE(setenv("PLANA_REBUILD_COMMAND", "echo 'fake.cpp(3): error C2143: boom'; exit 2", 1) == 0);
    plana::platform::ChildProcess Script;
    REQUIRE(Script.Start(plana::agent::BuildRebuildRestartLaunchRequest(RepositoryRoot.string(), PlanPath), {}, Error));
    std::optional<int> ExitCode;
    for (int Attempt = 0; Attempt < 1500 && !ExitCode.has_value(); ++Attempt) {
        (void)Script.TakeOutputLines();
        (void)Script.TakeErrorLines();
        ExitCode = Script.GetExitCode();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(unsetenv("PLANA_REBUILD_COMMAND") == 0);
    REQUIRE(ExitCode == std::optional<int>(0));
    for (int Attempt = 0; Attempt < 500 && !std::filesystem::exists(Marker); ++Attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(std::filesystem::exists(Marker));

    const std::optional<plana::agent::AiChatRestartInfo> Taken = plana::agent::TakeAiChatRestartResult(PlanPath);
    REQUIRE(Taken.has_value());
    const plana::agent::AiChatRestartInfo Info = Taken.value_or(plana::agent::AiChatRestartInfo{});
    CHECK(Info.BuildExitCode == 2);
    CHECK(Info.BuildLogTail.find("error C2143: boom") != std::string::npos);
    std::filesystem::remove_all(Directory);
}
#endif
