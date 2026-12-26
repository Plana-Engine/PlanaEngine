#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AiChatCodeCheckpoint.h"
#include "plana/agent/AiChatReloadNotice.h"
#include "plana/agent/AiChatRestart.h"
#include "plana/agent/AiChatSession.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"

#if !defined(PLANA_TEST_FAKE_ACP_AGENT_PATH)
#define PLANA_TEST_FAKE_ACP_AGENT_PATH "plana_test_fake_acp_agent"
#endif
#if !defined(PLANA_TEST_CONTENT_DIR)
#define PLANA_TEST_CONTENT_DIR "content"
#endif

namespace {

using plana::agent::AiChatEntry;
using plana::agent::AiChatEntryKind;

bool PollUntil(plana::agent::AiChatSession& Session, const std::function<bool()>& Condition) {
    for (plana::i32 Attempt = 0; Attempt < 1500; ++Attempt) {
        Session.Poll();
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

std::size_t IndexOfLastEntry(const plana::agent::AiChatSession& Session, AiChatEntryKind Kind) {
    const std::vector<AiChatEntry>& Entries = Session.GetEntries();
    for (std::size_t Index = Entries.size(); Index > 0; --Index) {
        if (Entries[Index - 1u].Kind == Kind) {
            return Index - 1u;
        }
    }
    return Entries.size();
}

bool WaitForQuestion(plana::agent::AiChatSession& Session) {
    return PollUntil(Session, [&] {
        const std::vector<AiChatEntry> Questions = EntriesOfKind(Session, AiChatEntryKind::Question);
        return !Questions.empty() && !Questions.back().Answered;
    });
}

plana::agent::AiChatConfig MakeFakeConfig(std::vector<std::string> Arguments = {}) {
    plana::agent::AiChatConfig Config;
    Config.Agent = plana::agent::AiChatAgentConfig{
        .Id = "fake",
        .DisplayName = "Fake Agent",
        .Commands = {{"plana_no_such_agent_command"}, {PLANA_TEST_FAKE_ACP_AGENT_PATH}},
        .RegistryId = {},
        .PreferredModeIds = {"auto", "acceptEdits"},
        .SignInMethodIds = {"fake-login", "fake-program"},
        .SetupHint = "Install the fake agent.",
    };
    Config.Program = {
        .ExecutablePath = PLANA_TEST_FAKE_ACP_AGENT_PATH,
        .Arguments = std::move(Arguments),
    };
    Config.WorkingDirectory = std::filesystem::current_path().string();
    Config.McpServers = {plana::agent::MakeEngineMcpServer(45123, "secret")};
    return Config;
}

}  // namespace

TEST_CASE(
    "AI chat offers Claude Code, Codex and Google Antigravity and reads extra agents from a file",
    "[agent][ai_chat]"
) {
    const std::vector<plana::agent::AiChatAgentConfig> Builtin = plana::agent::GetBuiltinAiChatAgents();
    REQUIRE(Builtin.size() == 3u);
    CHECK(Builtin[0].Id == "claude");
    CHECK(Builtin[0].PreferredModeIds == std::vector<std::string>{"auto", "acceptEdits"});
    CHECK(Builtin[1].Id == "codex");
    CHECK(Builtin[2].Id == "antigravity");
    CHECK(std::ranges::none_of(Builtin, [](const plana::agent::AiChatAgentConfig& Agent) {
        return Agent.RegistryId.empty();
    }));

    const std::filesystem::path Path = plana::test::MakeUniqueTemporaryPath("ai_chat_agents", ".json");
    std::ofstream(Path) << R"json({"agents": [
        {"id": "codex", "display_name": "Codex (local build)", "commands": [["node", "codex.js", "--acp"]]},
        {"id": "my_agent", "commands": [["my-agent", "--acp"]], "registry_id": "my-acp", "preferred_mode_ids": ["auto"]}
    ]})json";
    plana::core::Result<std::vector<plana::agent::AiChatAgentConfig>> Loaded =
        plana::agent::LoadAiChatAgents(Path.string());
    if (!Loaded) {
        FAIL(Loaded.error().Message);
    }
    const std::vector<plana::agent::AiChatAgentConfig> Agents = *std::move(Loaded);
    REQUIRE(Agents.size() == 4u);
    CHECK(Agents[1].DisplayName == "Codex (local build)");
    CHECK(Agents[1].Commands.front() == std::vector<std::string>{"node", "codex.js", "--acp"});
    CHECK(Agents[3].Id == "my_agent");
    CHECK(Agents[3].DisplayName == "my_agent");
    CHECK(Agents[3].RegistryId == "my-acp");
    CHECK(Agents[3].PreferredModeIds == std::vector<std::string>{"auto"});

    std::ofstream(Path) << R"({"agents": [{"id": "no_command"}]})";
    const plana::core::Result<std::vector<plana::agent::AiChatAgentConfig>> Malformed =
        plana::agent::LoadAiChatAgents(Path.string());
    REQUIRE_FALSE(Malformed);
    CHECK(Malformed.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK(Malformed.error().Message.find(Path.string()) != std::string::npos);
    CHECK(Malformed.error().Message.find("commands") != std::string::npos);
    std::ofstream(Path) << R"({"agents": 5})";
    const plana::core::Result<std::vector<plana::agent::AiChatAgentConfig>> NoArray =
        plana::agent::LoadAiChatAgents(Path.string());
    REQUIRE_FALSE(NoArray);
    CHECK(NoArray.error().Message.find("needs an \"agents\" array") != std::string::npos);
    std::filesystem::remove(Path);

    const plana::core::Result<std::vector<plana::agent::AiChatAgentConfig>> Missing =
        plana::agent::LoadAiChatAgents(Path.string());
    REQUIRE(Missing);
    CHECK(Missing->size() == 3u);  // no file: built-in agents only
}

TEST_CASE("AI chat hides its context lines when a conversation is replayed", "[agent][ai_chat]") {
    using plana::agent::StripAiChatContextLines;
    CHECK(StripAiChatContextLines("[Plana Editor] game=a; scene=b\n\n블럭을 쌓아 줘") == "블럭을 쌓아 줘");
    CHECK(
        StripAiChatContextLines("[Plana Editor instructions] Be brief.\n\n[Plana Editor] game=a\n\nhello") == "hello"
    );
    CHECK(
        StripAiChatContextLines(
            "[Plana Editor instructions] Be brief.\nNo tables.\n[Plana Editor instructions end]\n\n[Plana Editor] "
            "game=a\n\nhello"
        ) == "hello"
    );
    CHECK(StripAiChatContextLines("[Plana Editor] game=a\n\n[Plana Editor notice] built\nin 3 s").empty());
    CHECK(StripAiChatContextLines("plain text") == "plain text");
    CHECK(StripAiChatContextLines("[Plana Editor] only a header").empty());
}

TEST_CASE("AI chat turns ACP messages into chat entries", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    const auto Chunk = [&](const std::string& Text) {
        plana::core::Json Message = plana::test::ParseJsonText(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{)"
            R"("sessionUpdate":"agent_message_chunk","content":{"type":"text"}}}})"
        );
        Message["params"]["update"]["content"]["text"] = Text;
        Session.ApplyOutputLine(plana::core::ToCompactJsonText(Message));
    };
    Chunk("안녕");
    Chunk("하세요");
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::Assistant).size() == 1u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant)[0].Text == "안녕하세요");

    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"tool_call",)"
        R"("toolCallId":"t9","title":"mcp__plana__entity_patch","status":"pending","rawInput":{"uuid":"u"}}}})"
    );
    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{)"
        R"("sessionUpdate":"tool_call_update","toolCallId":"t9","status":"failed","rawOutput":"no such entity"}}})"
    );
    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{)"
        R"("sessionUpdate":"tool_call_update","toolCallId":"t9","status":"failed"}}})"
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

    Chunk("끝");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).size() == 2u);

    Session.AddNote(AiChatEntryKind::Status, "a note while the AI is still writing");
    Chunk("까지");
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::Assistant).size() == 2u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant)[1].Text == "끝까지");

    const std::size_t Count = Session.GetEntries().size();
    Session.ApplyOutputLine("not json at all");  // agent log noise on stdout is not a chat entry
    CHECK(Session.GetEntries().size() == Count);
}

TEST_CASE("AI chat entries revision advances only when entries change", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    CHECK(Session.GetEntriesRevision() == 0u);
    Session.ClearEntries();
    CHECK(Session.GetEntriesRevision() == 0u);
    Session.ApplyOutputLine("not json");
    CHECK(Session.GetEntriesRevision() == 0u);

    Session.AddNote(AiChatEntryKind::Status, "Connected");
    const plana::u64 AfterNote = Session.GetEntriesRevision();
    CHECK(AfterNote > 0u);

    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{)"
        R"("sessionUpdate":"agent_message_chunk","content":{"type":"text","text":"hello"}}}})"
    );
    const plana::u64 AfterFirstChunk = Session.GetEntriesRevision();
    CHECK(AfterFirstChunk > AfterNote);

    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{)"
        R"("sessionUpdate":"agent_message_chunk","content":{"type":"text","text":""}}}})"
    );
    CHECK(Session.GetEntriesRevision() == AfterFirstChunk);

    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{)"
        R"("sessionUpdate":"agent_message_chunk","content":{"type":"text","text":" world"}}}})"
    );
    const plana::u64 AfterSecondChunk = Session.GetEntriesRevision();
    CHECK(AfterSecondChunk > AfterFirstChunk);

    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","id":7,"method":"session/request_permission","params":{"sessionId":"s",)"
        R"("toolCall":{"toolCallId":"t1","title":"edit"},"options":[{"optionId":"allow","name":"Allow","kind":"allow_once"}]}})"
    );
    const plana::u64 AfterPermission = Session.GetEntriesRevision();
    CHECK(AfterPermission > AfterSecondChunk);

    const std::size_t PermissionIndex = IndexOfLastEntry(Session, AiChatEntryKind::PermissionRequest);
    CHECK_FALSE(Session.Answer(PermissionIndex, "no_such_option"));
    CHECK(Session.GetEntriesRevision() == AfterPermission);
    CHECK(Session.Answer(PermissionIndex, "allow"));
    const plana::u64 AfterAnswer = Session.GetEntriesRevision();
    CHECK(AfterAnswer > AfterPermission);

    Session.ClearEntries();
    const plana::u64 AfterClear = Session.GetEntriesRevision();
    CHECK(AfterClear > AfterAnswer);
    Session.ClearEntries();
    CHECK(Session.GetEntriesRevision() == AfterClear);
}

TEST_CASE("AI chat opens every conversation in the mode the person picked", "[agent][ai_chat]") {
    plana::agent::AiChatConfig Config = MakeFakeConfig();
    SECTION("new conversation") {
        Config.PickedModeId = "default";
    }
    SECTION("continued conversation") {
        Config.PickedModeId = "acceptEdits";
        Config.ResumeSessionId = "fake-session-0";
    }
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(Config));
    Session.Send("hello");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(Session.GetCurrentModeId() == Config.PickedModeId);
}

TEST_CASE("AI chat talks to an ACP agent process", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Config = MakeFakeConfig();
    Config.Instructions = "Be brief.";
    REQUIRE(Session.Start(Config));
    Session.Send("블럭을 쌓아 줘", "[Plana Editor] scene=engine://scenes/a.scene.json");
    CHECK(Session.IsBusy());  // queued until the conversation is open
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(Session.GetAgentTitle() == "Fake Agent 1.0");
    CHECK(Session.GetSessionId() == "fake-session-1");
    REQUIRE(Session.GetModes().size() == 2u);
    CHECK(Session.GetCurrentModeId() == "acceptEdits");  // "auto" is not offered: the next preferred mode was picked

    const std::vector<AiChatEntry> Users = EntriesOfKind(Session, AiChatEntryKind::User);
    REQUIRE(Users.size() == 1u);
    CHECK(Users[0].Text == "블럭을 쌓아 줘");  // instructions and context header go to the AI only
    const std::vector<AiChatEntry> Replies = EntriesOfKind(Session, AiChatEntryKind::Assistant);
    REQUIRE(Replies.size() == 1u);
    CHECK(
        Replies[0].Text ==
        "Echo: [Plana Editor instructions] Be brief.\n[Plana Editor instructions end]\n\n[Plana Editor] "
        "scene=engine://scenes/a.scene.json\n\n"
        "블럭을 쌓아 줘"
    );
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::ToolCall).size() == 1u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::ToolCall)[0].Text == "engine: world_query");
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::ToolResult).size() == 1u);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::ToolResult)[0].Detail == R"({"entity_count": 3})");

    Session.Send("show setup");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    const plana::core::Json Setup =
        plana::test::ParseJsonText(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text);
    CHECK(Setup["cwd"] == Config.WorkingDirectory);
    REQUIRE(Setup["mcpServers"].Size() == 1u);
    CHECK(Setup["mcpServers"][0]["name"] == "plana");
    CHECK(Setup["mcpServers"][0]["type"] == "http");
    CHECK(Setup["mcpServers"][0]["url"] == "http://127.0.0.1:45123/mcp");
    CHECK(
        Setup["mcpServers"][0]["headers"] ==
        plana::test::ParseJsonText(R"([{"name":"Authorization","value":"Bearer secret"}])")
    );

    Session.SetMode("default");
    REQUIRE(PollUntil(Session, [&] {
        return Session.GetCurrentModeId() == "default";
    }));

    Session.Send("wait for me");
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsBusy();
    }));
    Session.Interrupt();
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(Session.GetEntries().back().Text == "Stopped");

    Session.Send("fail now");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(Session.GetEntries().back().Kind == AiChatEntryKind::Error);
    CHECK(Session.GetEntries().back().Text == "Fake failure: no reason");

    Session.Send("please exit");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsRunning();
    }));
    const std::vector<AiChatEntry> Statuses = EntriesOfKind(Session, AiChatEntryKind::Status);
    CHECK(Statuses.back().Text.find("Fake Agent exited (code 3)") != std::string::npos);
    CHECK(Session.GetEntries().back().Detail.find("fake agent: ready") != std::string::npos);
    Session.Send("anyone there?");
    CHECK(Session.GetEntries().back().Kind == AiChatEntryKind::Error);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::User).back().Text != "anyone there?");
}

TEST_CASE("AI chat gives its instructions as the system prompt to an agent that takes one", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Config = MakeFakeConfig({"--system-prompt"});
    Config.Instructions = "Be brief.";
    SECTION("new conversation") {}
    SECTION("continued conversation") {
        Config.ResumeSessionId = "fake-session-1";
    }
    REQUIRE(Session.Start(Config));
    Session.Send("show setup");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    const plana::core::Json Setup =
        plana::test::ParseJsonText(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text);
    CHECK(
        Setup["systemPrompt"] ==
        plana::test::ParseJsonText(R"({"mode":"append","content":[{"type":"text","text":"Be brief."}]})")
    );

    Session.Send("hello");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text == "Echo: hello");
}

TEST_CASE("AI chat marks a finished turn's steps and reports the agent's context use", "[agent][ai_chat]") {
    const auto StepsOf = [](const plana::agent::AiChatSession& Session, plana::u32 Turn) {
        return std::ranges::count(Session.GetEntries(), Turn, &AiChatEntry::StepOfTurn);
    };
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig()));
    CHECK_FALSE(Session.TryGetContextUse().has_value());
    Session.Send("do it in steps");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(StepsOf(Session, 1u) == 6);  // two calls, two results and what was said before each
    const std::vector<AiChatEntry> Replies = EntriesOfKind(Session, AiChatEntryKind::Assistant);
    REQUIRE(Replies.size() == 3u);
    CHECK(Replies[1].StepOfTurn == 1u);
    CHECK(Replies[2].StepOfTurn == 0u);
    CHECK(Replies[2].Text == "The box is gone from the scene, so nothing was moved.");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::User)[0].StepOfTurn == 0u);
    const plana::agent::AiChatContextUse Use = plana::test::ValueOf(Session.TryGetContextUse());
    CHECK(Use.UsedTokens == 90000u);
    CHECK(Use.WindowTokens == 200000u);

    Session.Send("ask before running");
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsWaitingForPermission();
    }));
    CHECK(Session.Answer(IndexOfLastEntry(Session, AiChatEntryKind::PermissionRequest), "allow-once"));
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(StepsOf(Session, 2u) == 0);  // a permission question and one answer: nothing to fold

    Session.Send("hello");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(StepsOf(Session, 2u) == 2);
    CHECK(StepsOf(Session, 1u) == 6);
}

TEST_CASE("AI chat holds queued turns until released and lists the person's ones", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig()));
    Session.Send("first");
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsAnswering();
    }));

    Session.SetHoldQueuedTurns(true);
    Session.Send("second");
    Session.SendEngineNotice("[Plana Editor] notice");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsAnswering();
    }));
    CHECK(Session.IsBusy());
    CHECK(Session.GetQueuedPersonMessages() == std::vector<std::string>{"second"});
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).size() == 1u);

    Session.SetHoldQueuedTurns(false);
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    const std::vector<AiChatEntry> Replies = EntriesOfKind(Session, AiChatEntryKind::Assistant);
    REQUIRE(Replies.size() == 3u);
    CHECK(Replies[1].Text.ends_with("second"));
    CHECK(Session.GetQueuedPersonMessages().empty());
    CHECK(Session.GetAnswerCount() == 3u);
}

TEST_CASE("A build result reaches the AI before the messages that waited for it", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig()));
    Session.SetHoldQueuedTurns(true);
    Session.Send("is it done?");
    Session.SendEngineNotice("build result", {}, plana::agent::AiChatNoticeOrder::BeforeWaitingMessages);
    Session.SetHoldQueuedTurns(false);
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    const std::vector<AiChatEntry> Replies = EntriesOfKind(Session, AiChatEntryKind::Assistant);
    REQUIRE(Replies.size() == 2u);
    CHECK(Replies[0].Text.ends_with("build result"));
    CHECK(Replies[1].Text.ends_with("is it done?"));
}

TEST_CASE("A failed reload wakes an idle AI once", "[agent][ai_chat]") {
    using plana::agent::AiChatReloadNotice;
    using Failures = std::map<std::string, std::string>;
    AiChatReloadNotice Notice;
    AiChatReloadNotice::TimePoint Now{};
    // Asks as the first frame that sees Failed does, then once the failure has settled.
    const auto Settle = [&](const Failures& Failed, bool Idle = true) {
        CHECK_FALSE(Notice.Update(Failed, Idle, Now).has_value());
        Now += AiChatReloadNotice::SettleTime;
        return Notice.Update(Failed, Idle, Now);
    };
    const Failures Broken{{"game://a.png", "unknown image type"}, {"shader/b.slang", "syntax error"}};

    CHECK_FALSE(Settle({}).has_value());
    CHECK_FALSE(Settle(Broken, false).has_value());
    const std::optional<std::string> Told = Notice.Update(Broken, true, Now);
    REQUIRE(Told.has_value());
    CHECK(plana::test::ValueOf(Told).contains("game://a.png: unknown image type"));
    CHECK(plana::test::ValueOf(Told).contains("shader/b.slang: syntax error"));
    CHECK_FALSE(Settle(Broken).has_value());

    // A file that loads again and breaks again is news.
    CHECK_FALSE(Settle({}).has_value());
    CHECK(Settle(Broken).has_value());

    // Fixes that keep failing stop waking the AI until the person writes.
    CHECK(Settle({{"game://a.png", "third problem"}}).has_value());
    const Failures Fourth{{"game://a.png", "fourth problem"}};
    CHECK_FALSE(Settle(Fourth).has_value());
    Notice.OnPersonMessage();
    CHECK(Notice.Update(Fourth, true, Now).has_value());
}

TEST_CASE("AI chat shows the agent's permission options and sends the chosen one", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig()));

    Session.Send("ask before running");
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsWaitingForPermission();
    }));
    std::vector<AiChatEntry> Requests = EntriesOfKind(Session, AiChatEntryKind::PermissionRequest);
    REQUIRE(Requests.size() == 1u);
    CHECK(Requests[0].Text == "Run echo hi");
    CHECK(Requests[0].Detail == "echo hi");
    REQUIRE(Requests[0].Choices.size() == 3u);
    CHECK(Requests[0].Choices[1].Name == "Always allow");
    CHECK(Session.IsBusy());

    CHECK_FALSE(Session.Answer(IndexOfLastEntry(Session, AiChatEntryKind::PermissionRequest), "no-such-option"));
    CHECK(Session.IsWaitingForPermission());
    CHECK(Session.Answer(IndexOfLastEntry(Session, AiChatEntryKind::PermissionRequest), "allow-always"));
    CHECK_FALSE(Session.IsWaitingForPermission());
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(EntriesOfKind(Session, AiChatEntryKind::PermissionRequest)[0].AnswerName == "Always allow");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text == "chose allow-always");

    Session.Send("ask again");
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsWaitingForPermission();
    }));
    Session.Interrupt();
    CHECK_FALSE(Session.IsWaitingForPermission());
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    Requests = EntriesOfKind(Session, AiChatEntryKind::PermissionRequest);
    REQUIRE(Requests.size() == 2u);
    CHECK(Requests[1].AnswerName == "Cancelled");
    CHECK(Session.GetEntries().back().Text == "Stopped");
}

TEST_CASE("AI chat continues a saved conversation or says that it cannot", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Config = MakeFakeConfig();
    Config.ResumeSessionId = "fake-session-1";
    REQUIRE(Session.Start(Config));
    REQUIRE(PollUntil(Session, [&] {
        return !EntriesOfKind(Session, AiChatEntryKind::Assistant).empty() &&
            Session.GetEntries().back().Text == "Continuing the conversation";
    }));
    const std::vector<AiChatEntry> Users = EntriesOfKind(Session, AiChatEntryKind::User);
    REQUIRE(Users.size() == 1u);
    CHECK(Users[0].Text == "earlier question");  // replayed, context header hidden
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant)[0].Text == "earlier answer");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::ToolCall)[0].StepOfTurn == 1u);
    CHECK(Session.GetSessionId() == "fake-session-1");
    Session.Stop();

    plana::agent::AiChatSession Fresh;
    Config = MakeFakeConfig({"--no-load"});
    Config.ResumeSessionId = "fake-session-1";
    REQUIRE(Fresh.Start(Config));
    Fresh.Send("hello");
    REQUIRE(PollUntil(Fresh, [&] {
        return !Fresh.IsBusy();
    }));
    CHECK(EntriesOfKind(Fresh, AiChatEntryKind::Error).empty());
    CHECK(EntriesOfKind(Fresh, AiChatEntryKind::Assistant).back().Text.ends_with("hello"));
    CHECK(std::ranges::any_of(Fresh.GetEntries(), [](const AiChatEntry& Entry) {
        return Entry.Text.find("cannot continue a saved conversation") != std::string::npos;
    }));
}

TEST_CASE("AI chat keeps a saved conversation that could not be opened this time", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Config = MakeFakeConfig({"--fail-load"});
    Config.ResumeSessionId = "fake-session-1";
    REQUIRE(Session.Start(Config));
    Session.Send("hello");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsRunning();
    }));
    const std::vector<AiChatEntry> Errors = EntriesOfKind(Session, AiChatEntryKind::Error);
    CHECK(std::ranges::any_of(Errors, [](const AiChatEntry& Entry) {
        return Entry.Text.contains("Could not continue the conversation: No network");
    }));
    CHECK(std::ranges::contains(Errors, "The message was not sent", &AiChatEntry::Text));

    Config.Program = MakeFakeConfig().Program;
    REQUIRE(Session.Start(Config));
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsReady();
    }));
    CHECK(Session.GetSessionId() == "fake-session-1");
    CHECK(std::ranges::contains(EntriesOfKind(Session, AiChatEntryKind::User), "earlier question", &AiChatEntry::Text));
}

TEST_CASE(
    "AI chat keeps one copy of the conversation and names an unsent message when its agent exits",
    "[agent][ai_chat]"
) {
    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Config = MakeFakeConfig();
    REQUIRE(Session.Start(Config));
    Session.Send("please exit");
    Session.Send("still waiting");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsRunning();
    }));
    const std::vector<AiChatEntry> Errors = EntriesOfKind(Session, AiChatEntryKind::Error);
    CHECK(std::ranges::contains(Errors, "The message was not sent", &AiChatEntry::Text));
    CHECK(Session.TakeUnsentPersonMessages() == std::vector<std::string>{"still waiting"});
    CHECK(Session.TakeUnsentPersonMessages().empty());

    Config.ResumeSessionId = Session.GetSessionId();
    REQUIRE(Session.Start(Config));
    Session.Send("hello again");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    const std::vector<AiChatEntry> Users = EntriesOfKind(Session, AiChatEntryKind::User);
    CHECK_FALSE(std::ranges::contains(Users, "earlier question", &AiChatEntry::Text));
    CHECK(Users.back().Text == "hello again");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text.ends_with("hello again"));
}

TEST_CASE("Stopping a reply leaves the messages after it in line", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig()));
    Session.Send("wait for me");
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsAnswering();
    }));
    Session.Send("then this");
    Session.Interrupt();
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text.ends_with("then this"));
}

TEST_CASE("What waited for an agent that did not start reaches it once it runs", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Missing = MakeFakeConfig();
    Missing.Program = {.ExecutablePath = "plana_no_such_agent_command", .Arguments = {}};
    REQUIRE_FALSE(Session.Start(Missing));
    Session.SendEngineNotice("build result");
    Session.QueuePersonMessages({"sent during the build"});
    CHECK(EntriesOfKind(Session, AiChatEntryKind::User).empty());
    REQUIRE(Session.GetWaitingMessages().size() == 2u);
    CHECK(Session.GetWaitingMessages()[0].Text == "build result");
    CHECK_FALSE(Session.GetWaitingMessages()[0].FromPerson);

    REQUIRE(Session.Start(MakeFakeConfig()));
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    const std::vector<AiChatEntry> Replies = EntriesOfKind(Session, AiChatEntryKind::Assistant);
    REQUIRE(Replies.size() == 2u);
    CHECK(Replies[0].Text.ends_with("build result"));
    CHECK(Replies[1].Text.ends_with("sent during the build"));
    CHECK(std::ranges::contains(Session.GetEntries(), "Engine: build result", &AiChatEntry::Text));
    CHECK(EntriesOfKind(Session, AiChatEntryKind::User).size() == 1u);
}

TEST_CASE("A message sent during a reply joins the conversation after that reply", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig()));
    CHECK(Session.IsOpening());
    Session.Send("wait for me");
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsAnswering();
    }));
    CHECK_FALSE(Session.IsOpening());
    const plana::u64 Revision = Session.GetEntriesRevision();
    Session.Send("then this");
    CHECK(Session.GetEntriesRevision() != Revision);
    CHECK(EntriesOfKind(Session, AiChatEntryKind::User).size() == 1u);

    constexpr std::string_view Plan =
        R"({"method":"session/update","params":{"update":{"sessionUpdate":"plan","entries":[)"
        R"({"content":"Look","status":"completed"},{"content":"Build","status":"in_progress"}]}}})";
    Session.ApplyOutputLine(Plan);
    CHECK(Session.GetCurrentStep() == "Build");

    Session.Interrupt();
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    CHECK(Session.GetCurrentStep().empty());
    const std::vector<AiChatEntry>& Entries = Session.GetEntries();
    const auto Stopped = std::ranges::find(Entries, "Stopped", &AiChatEntry::Text);
    const auto Second = std::ranges::find(Entries, "then this", &AiChatEntry::Text);
    REQUIRE(Second != Entries.end());
    CHECK(Stopped < Second);
}

TEST_CASE("The agent's own commands go out as typed", "[agent][ai_chat]") {
    using plana::agent::IsAiChatCommand;
    CHECK(IsAiChatCommand("/compact"));
    CHECK(IsAiChatCommand("/compact keep the plan"));
    CHECK_FALSE(IsAiChatCommand("/ or not"));
    CHECK_FALSE(IsAiChatCommand("/home/me/rock.png"));
    CHECK_FALSE(IsAiChatCommand("compact"));

    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Config = MakeFakeConfig();
    Config.Instructions = "Be brief.\nNo tables.";
    REQUIRE(Session.Start(Config));
    Session.Send("/compact", "[Plana Editor] game=a");
    Session.Send("hello", "[Plana Editor] game=a");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    const std::vector<AiChatEntry> Replies = EntriesOfKind(Session, AiChatEntryKind::Assistant);
    REQUIRE(Replies.size() == 2u);
    CHECK(Replies[0].Text.ends_with("/compact"));
    CHECK_FALSE(Replies[0].Text.contains("[Plana Editor"));
    CHECK(Replies[1].Text.contains("No tables."));
}

TEST_CASE("A permission question shows all that the tool would do", "[agent][ai_chat]") {
    const std::string Command = "echo " + std::string(2000u, 'x');
    plana::agent::AiChatSession Session;
    const auto Ask = [&Session](plana::i32 Id, plana::core::Json ToolCall) {
        Session.ApplyOutputLine(
            plana::core::ToCompactJsonText(
                {{"jsonrpc", "2.0"},
                 {"id", Id},
                 {"method", "session/request_permission"},
                 {"params", {{"toolCall", std::move(ToolCall)}}}}
            )
        );
        return Session.GetEntries().back().Detail;
    };
    CHECK(
        Ask(1, {{"toolCallId", "a"}, {"rawInput", {{"command", Command}, {"timeout", 5}}}}) == Command + "\ntimeout: 5"
    );

    // The question names only the call; what it changes was told before.
    Session.ApplyOutputLine(
        R"({"jsonrpc":"2.0","method":"session/update","params":{"update":{"sessionUpdate":"tool_call",)"
        R"("toolCallId":"b","title":"Edit a.txt","status":"pending","rawInput":{"file_path":"a.txt"},"content":[)"
        R"({"type":"diff","path":"a.txt","oldText":"same\nold\nend","newText":"same\nnew\nmore\nend"}]}}})"
    );
    CHECK(Ask(2, {{"toolCallId", "b"}}) == "a.txt\n- old\n+ new\n+ more");
    CHECK(Session.GetEntries().back().Text == "Edit a.txt");
}

TEST_CASE("AI chat asks how to sign in and then sends what waited", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig({"--require-login"})));
    Session.Send("hello");
    REQUIRE(WaitForQuestion(Session));
    const AiChatEntry Question = EntriesOfKind(Session, AiChatEntryKind::Question).back();
    CHECK(Question.Text == "Sign in to Fake Agent. It opens in your browser.");
    REQUIRE(Question.Choices.size() == 1u);  // not the API key, which nobody can type here
    CHECK(Question.Choices[0].Name == "Fake login");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).empty());

    CHECK(Session.Answer(IndexOfLastEntry(Session, AiChatEntryKind::Question), "fake-login"));
    CHECK(Session.IsSigningIn());
    REQUIRE(PollUntil(Session, [&] {
        return !EntriesOfKind(Session, AiChatEntryKind::Assistant).empty() && !Session.IsBusy();
    }));
    CHECK_FALSE(Session.IsSigningIn());
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text == "Echo: hello");
    CHECK(EntriesOfKind(Session, AiChatEntryKind::Error).empty());
}

TEST_CASE("AI chat continues a saved conversation after the sign-in it needed", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    plana::agent::AiChatConfig Config = MakeFakeConfig({"--require-login"});
    Config.ResumeSessionId = "fake-session-1";
    REQUIRE(Session.Start(Config));
    REQUIRE(WaitForQuestion(Session));
    CHECK_FALSE(Session.IsReady());
    CHECK(Session.GetSessionId() == "fake-session-1");
    CHECK(Session.Answer(IndexOfLastEntry(Session, AiChatEntryKind::Question), "fake-login"));
    REQUIRE(PollUntil(Session, [&] {
        return Session.IsReady();
    }));
    CHECK(Session.GetEntries().back().Text == "Continuing the conversation");
    CHECK(Session.GetSessionId() == "fake-session-1");
}

TEST_CASE("AI chat signs in with the agent's own program and starts the agent again", "[agent][ai_chat]") {
    const std::filesystem::path Folder = plana::test::MakeUniqueTemporaryPath("ai_chat_account");
    plana::agent::AiChatSession Session;
    SECTION("signed out") {
        std::filesystem::create_directories(Folder);
        REQUIRE(Session.Start(MakeFakeConfig({"--account-file", (Folder / "account").string()})));
        REQUIRE(WaitForQuestion(Session));
        CHECK(Session.GetSessionId().empty());  // the agent opened one, but keeps none without an account
        Session.Send("hello");  // waits for the account
        CHECK(Session.Answer(IndexOfLastEntry(Session, AiChatEntryKind::Question), "fake-program"));
        REQUIRE(PollUntil(Session, [&] {
            return !EntriesOfKind(Session, AiChatEntryKind::Assistant).empty() && !Session.IsBusy();
        }));
        CHECK(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text == "Echo: hello");
        CHECK(EntriesOfKind(Session, AiChatEntryKind::Question).size() == 1u);
        CHECK(EntriesOfKind(Session, AiChatEntryKind::Error).empty());
    }
    SECTION("the sign-in fails") {
        // The folder is missing, so the program cannot write the account.
        REQUIRE(Session.Start(MakeFakeConfig({"--account-file", (Folder / "account").string()})));
        REQUIRE(WaitForQuestion(Session));
        CHECK(Session.Answer(IndexOfLastEntry(Session, AiChatEntryKind::Question), "fake-program"));
        REQUIRE(WaitForQuestion(Session));
        CHECK(EntriesOfKind(Session, AiChatEntryKind::Error).size() == 1u);
        CHECK(EntriesOfKind(Session, AiChatEntryKind::Question).size() == 2u);
        CHECK(Session.IsRunning());
    }
    Session.Stop();
    std::filesystem::remove_all(Folder);
}

TEST_CASE("AI chat says when the agent cannot reach the game", "[agent][ai_chat]") {
    plana::agent::AiChatSession Session;
    REQUIRE(Session.Start(MakeFakeConfig({"--no-http-mcp"})));
    Session.Send("show setup");
    REQUIRE(PollUntil(Session, [&] {
        return !Session.IsBusy();
    }));
    REQUIRE(EntriesOfKind(Session, AiChatEntryKind::Error).size() == 1u);
    CHECK(
        EntriesOfKind(Session, AiChatEntryKind::Error)[0].Text ==
        "Fake Agent cannot reach this game: it takes no MCP server over HTTP"
    );
    const plana::core::Json Setup =
        plana::test::ParseJsonText(EntriesOfKind(Session, AiChatEntryKind::Assistant).back().Text);
    CHECK(Setup["mcpServers"].Size() == 0u);
}

TEST_CASE("AI chat takes the first of an agent's commands that is on this PC", "[agent][ai_chat]") {
    plana::agent::AiChatAgentConfig Agent = MakeFakeConfig().Agent;
    const plana::platform::ProcessLaunchRequest Found =
        plana::test::ValueOf(plana::agent::FindAiChatAgentOnPath(Agent));
    CHECK(std::filesystem::path(Found.ExecutablePath).stem() == "plana_test_fake_acp_agent");
    Agent.Commands.pop_back();
    CHECK_FALSE(plana::agent::FindAiChatAgentOnPath(Agent).has_value());
}

TEST_CASE("Child process can be killed while it waits for input", "[agent][platform][ai_chat]") {
    plana::platform::ChildProcess Process;
    REQUIRE(Process.Start({.ExecutablePath = PLANA_TEST_FAKE_ACP_AGENT_PATH, .Arguments = {}}, {}).has_value());
    const plana::core::Result<void> Again =
        Process.Start({.ExecutablePath = PLANA_TEST_FAKE_ACP_AGENT_PATH, .Arguments = {}}, {});
    REQUIRE_FALSE(Again.has_value());
    CHECK(Again.error().Code == plana::core::ErrorCode::Refused);
    CHECK(Process.IsRunning());
    Process.Terminate();
    CHECK_FALSE(Process.IsRunning());
    CHECK_FALSE(Process.WriteLine("{}"));
}

TEST_CASE("AI chat restart keeps the arguments but reopens the current scene", "[agent][ai_chat]") {
    using plana::agent::ReplaceFlagArgument;
    CHECK(
        ReplaceFlagArgument(
            {"--editor", "--scene", "old.scene.json", "--maximized"},
            "--scene",
            "game://scenes/new.scene.json"
        ) == std::vector<std::string>{"--editor", "--maximized", "--scene", "game://scenes/new.scene.json"}
    );
    CHECK(ReplaceFlagArgument({"--scene", "old.scene.json"}, "--scene", "") == std::vector<std::string>{});
    CHECK(ReplaceFlagArgument({}, "--scene", "a.scene.json") == std::vector<std::string>{"--scene", "a.scene.json"});
    CHECK(
        ReplaceFlagArgument({"--editor", "--ai-chat-dir", "a"}, "--ai-chat-dir", "b") ==
        std::vector<std::string>{"--editor", "--ai-chat-dir", "b"}
    );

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
    Plan.Arguments = {"--editor", "--scene", "game://scenes/a b.scene.json"};
    Plan.ScenePath = "game://scenes/a b.scene.json";
    Plan.LogPath = (Directory / "rebuild.log").string();
    Plan.ResultPath = (Directory / "restart_result.json").string();
    Plan.PersonMessages = {"총 쏴 봐", "고마워"};
    const std::string PlanPath = (Directory / "restart_plan.json").string();
    REQUIRE(plana::agent::WriteAiChatRestartPlan(PlanPath, Plan));

    const plana::core::Json Written = plana::test::ReadJsonFile(PlanPath);
    CHECK(Written["argument_line"] == R"(--editor --scene "game://scenes/a b.scene.json")");
    CHECK(Written["arguments"].Size() == 3u);

    CHECK_FALSE(plana::agent::TakeAiChatRestartResult(PlanPath).has_value());

    std::ofstream(Plan.LogPath) << "[1/2] Building\nGameModule.cpp(12): error C2065: 'Speed': undeclared identifier\n";
    std::ofstream(Plan.ResultPath) << R"({"build_exit_code": 1})";
    const std::optional<plana::agent::AiChatRestartInfo> Taken = plana::agent::TakeAiChatRestartResult(PlanPath);
    REQUIRE(Taken.has_value());
    const plana::agent::AiChatRestartInfo Info = Taken.value_or(plana::agent::AiChatRestartInfo{});
    CHECK(Info.BuildExitCode == 1);
    CHECK(Info.ScenePath == "game://scenes/a b.scene.json");
    CHECK(Info.BuildLogTail.find("error C2065") != std::string::npos);
    CHECK_FALSE(Info.EngineStopped);
    CHECK(Info.PersonMessages == Plan.PersonMessages);  // the person's queued messages go out after the result
    const std::string Message = plana::agent::BuildAiChatRestartMessage(Info);
    CHECK(Message.find("FAILED") != std::string::npos);
    CHECK(Message.find("error C2065") != std::string::npos);
    CHECK(Message.find("stopped it") == std::string::npos);
    CHECK_FALSE(plana::agent::TakeAiChatRestartResult(PlanPath).has_value());  // taken once

    REQUIRE(plana::agent::WriteAiChatRestartPlan(PlanPath, Plan));
    std::ofstream(Plan.ResultPath) << R"({"build_exit_code": 0, "engine_stopped": true})";
    const std::optional<plana::agent::AiChatRestartInfo> Stopped = plana::agent::TakeAiChatRestartResult(PlanPath);
    REQUIRE(Stopped.has_value());
    CHECK(plana::test::ValueOf(Stopped).EngineStopped);
    const std::string Success =
        plana::agent::BuildAiChatRestartMessage(Stopped.value_or(plana::agent::AiChatRestartInfo{}));
    CHECK(Success.find("succeeded") != std::string::npos);
    CHECK(Success.find("stopped it") != std::string::npos);
    std::filesystem::remove_all(Directory);
}

TEST_CASE("A Fast Restart goes through the restart plan and its outcome reaches the AI", "[agent][ai_chat]") {
    plana::agent::RebuildRestartSwitch Switch;
    Switch.SetAvailable(true);
    Switch.Request({.Fresh = true});
    const std::optional<plana::agent::RebuildRestartOptions> Requested = Switch.TakeRequest();
    REQUIRE(Requested.has_value());
    CHECK(plana::test::ValueOf(Requested).Fresh);

    const std::filesystem::path Directory = plana::test::MakeUniqueTemporaryPath("ai_chat_fast_restart");
    std::filesystem::create_directories(Directory);
    plana::agent::AiChatRestartPlan Plan;
    Plan.Executable = "C:/Plana Engine/bin/horror_sample.exe";
    Plan.Arguments = {"--editor"};
    Plan.ScenePath = "game://scenes/hotel.scene.json";
    Plan.FastRestartPath = (Directory / "fast_restart.json").string();
    Plan.LogPath = (Directory / "rebuild.log").string();
    Plan.ResultPath = (Directory / "restart_result.json").string();
    const std::string PlanPath = (Directory / "restart_plan.json").string();
    REQUIRE(plana::agent::WriteAiChatRestartPlan(PlanPath, Plan));
    CHECK(plana::test::ReadJsonFile(PlanPath)["fast_restart_path"] == Plan.FastRestartPath);

    std::ofstream(
        Plan.ResultPath
    ) << R"({"build_exit_code": 0, "engine_stopped": false, "build_sec": 12.4, "launched_unix_ms": 1797000000000})";
    std::optional<plana::agent::AiChatRestartInfo> Taken = plana::agent::TakeAiChatRestartResult(PlanPath);
    REQUIRE(Taken.has_value());
    plana::agent::AiChatRestartInfo Info = Taken.value_or(plana::agent::AiChatRestartInfo{});
    CHECK(Info.FastRestartPath == Plan.FastRestartPath);
    CHECK(Info.BuildSec == 12.4);
    CHECK(Info.LaunchedUnixMs == 1797000000000);

    Info.StartSec = 3.5;
    Info.RestoreMs = 41.0;
    Info.Dropped = {"Door.old_flag: no such field in this build"};
    const std::string Message = plana::agent::BuildAiChatRestartMessage(Info);
    CHECK(Message.find("where the game was") != std::string::npos);
    CHECK(Message.find("- Door.old_flag: no such field in this build") != std::string::npos);
    CHECK(Message.find("Times: build 12 s, start 3.5 s, restore 41 ms.") != std::string::npos);

    Info.Dropped.clear();
    Info.RestoreError = "scene file not found";
    const std::string Failed = plana::agent::BuildAiChatRestartMessage(Info);
    CHECK(Failed.find("started from its saved file") != std::string::npos);
    CHECK(Failed.find("scene file not found") != std::string::npos);
    std::filesystem::remove_all(Directory);
}

namespace {

struct RebuildRun {
    std::optional<plana::agent::AiChatRebuildResult> Result;
    std::string StartError;
};

[[nodiscard]] std::filesystem::path MakeRunningExecutable(const std::filesystem::path& Directory) {
    std::filesystem::path Executable = Directory / "engine_under_build.exe";
    std::ofstream(Executable) << "old";
    std::filesystem::last_write_time(Executable, std::filesystem::file_time_type::clock::now() - std::chrono::hours(1));
    return Executable;
}

// Builds target `engine_under_build` of a small CMake project whose custom target runs Command.
[[nodiscard]] RebuildRun RunRebuild(
    plana::agent::AiChatRebuild& Rebuild,
    const std::filesystem::path& Directory,
    std::string_view Command
) {
    const std::filesystem::path RepositoryRoot = std::filesystem::path(PLANA_TEST_CONTENT_DIR).parent_path();
    const std::filesystem::path Build = Directory / "build";
    std::filesystem::create_directories(Build);
    std::ofstream(Directory / "CMakeLists.txt") << std::format(
        "cmake_minimum_required(VERSION 3.28)\nproject(rebuild NONE)\nadd_custom_target(plana_cli)\n"
        "add_custom_target(engine_under_build {})\n",
        Command
    );
    plana::platform::ChildProcess Configure;
    REQUIRE(Configure
                .Start(
                    {.ExecutablePath = PLANA_TEST_CMAKE_COMMAND,
                     .Arguments =
                         {"-S",
                          Directory.string(),
                          "-B",
                          Build.string(),
                          "-G",
                          PLANA_TEST_CMAKE_GENERATOR,
                          std::string("-DCMAKE_MAKE_PROGRAM=") + PLANA_TEST_CMAKE_MAKE_PROGRAM}},
                    {}
                )
                .has_value());
    for (plana::i32 Attempt = 0; Attempt < 3000 && !Configure.GetExitCode().has_value(); ++Attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(Configure.GetExitCode() == std::optional<plana::i32>(0));

    RebuildRun Run;
    if (const auto Started = Rebuild.Start(RepositoryRoot, Build.string(), Directory / "rebuild.log"); !Started) {
        Run.StartError = Started.error().Message;
        return Run;
    }
    for (plana::i32 Attempt = 0; Attempt < 6000 && !Run.Result.has_value(); ++Attempt) {
        Run.Result = Rebuild.TakeResult();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_FALSE(Rebuild.TakeResult().has_value());  // taken once
    return Run;
}

}  // namespace

TEST_CASE("A build beside the running engine tells whether the engine itself changed", "[agent][ai_chat]") {
    const plana::test::ScopedTemporaryDirectory Directory("ai_chat_rebuild");
    plana::agent::AiChatRebuild Rebuild(MakeRunningExecutable(Directory.Path));

    const RebuildRun GameOnly = RunRebuild(Rebuild, Directory.Path, "COMMAND ${CMAKE_COMMAND} -E echo game_code_built");
    CHECK(GameOnly.StartError.empty());
    REQUIRE(GameOnly.Result.has_value());
    const plana::agent::AiChatRebuildResult GameResult = plana::test::ValueOf(GameOnly.Result);
    CHECK(GameResult.ExitCode == 0);
    CHECK_FALSE(GameResult.EngineChanged);
    CHECK(GameResult.BuildSec > 0.0);
    CHECK(GameResult.LogTail.find("game_code_built") != std::string::npos);

    const RebuildRun Engine = RunRebuild(
        Rebuild,
        Directory.Path,
        "COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_SOURCE_DIR}/engine_under_build.exe"
    );
    REQUIRE(Engine.Result.has_value());
    CHECK(plana::test::ValueOf(Engine.Result).ExitCode == 0);
    CHECK(plana::test::ValueOf(Engine.Result).EngineChanged);

    const RebuildRun Broken = RunRebuild(Rebuild, Directory.Path, "COMMAND ${CMAKE_COMMAND} -E cat no_such_source.cpp");
    REQUIRE(Broken.Result.has_value());
    const plana::agent::AiChatRebuildResult BrokenResult = plana::test::ValueOf(Broken.Result);
    CHECK(BrokenResult.ExitCode != 0);
    const std::string Message = plana::agent::BuildAiChatBuildFailedMessage(BrokenResult);
    CHECK(Message.find("FAILED") != std::string::npos);
    CHECK(Message.find("the game goes on with the code it had") != std::string::npos);
    CHECK(Message.find("no_such_source.cpp") != std::string::npos);
}

TEST_CASE("A build after a failed one still knows that the running engine is out of date", "[agent][ai_chat]") {
    const plana::test::ScopedTemporaryDirectory Directory("ai_chat_rebuild_after_failure");
    plana::agent::AiChatRebuild Rebuild(MakeRunningExecutable(Directory.Path));

    const RebuildRun LinkedThenFailed = RunRebuild(
        Rebuild,
        Directory.Path,
        "COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_SOURCE_DIR}/engine_under_build.exe "
        "COMMAND ${CMAKE_COMMAND} -E cat no_such_source.cpp"
    );
    CHECK(plana::test::ValueOf(LinkedThenFailed.Result).ExitCode != 0);

    const RebuildRun GameOnly = RunRebuild(Rebuild, Directory.Path, "COMMAND ${CMAKE_COMMAND} -E echo game_code_built");
    CHECK(plana::test::ValueOf(GameOnly.Result).ExitCode == 0);
    CHECK(plana::test::ValueOf(GameOnly.Result).EngineChanged);
}

TEST_CASE("A build that the person stops ends at once and leaves the next one alone", "[agent][ai_chat]") {
    const plana::test::ScopedTemporaryDirectory Directory("ai_chat_rebuild_stopped");
    plana::agent::AiChatRebuild Rebuild(MakeRunningExecutable(Directory.Path));
    const std::string Slow = "COMMAND ${CMAKE_COMMAND} -E sleep 1 COMMAND ${CMAKE_COMMAND} -E touch built";
    CHECK(plana::test::ValueOf(RunRebuild(Rebuild, Directory.Path, Slow).Result).ExitCode == 0);
    const std::filesystem::path Built = Directory.Path / "build" / "built";
    REQUIRE(std::filesystem::remove(Built));

    const std::filesystem::path RepositoryRoot = std::filesystem::path(PLANA_TEST_CONTENT_DIR).parent_path();
    REQUIRE(Rebuild.Start(RepositoryRoot, (Directory.Path / "build").string(), Directory.Path / "rebuild.log"));
    Rebuild.Cancel();
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    CHECK_FALSE(std::filesystem::exists(Built));
    CHECK(plana::test::ValueOf(RunRebuild(Rebuild, Directory.Path, Slow).Result).ExitCode == 0);
    CHECK(std::filesystem::exists(Built));
}

TEST_CASE("The AI reads what a swap of game code kept and lost", "[agent][ai_chat]") {
    const plana::agent::AiChatRebuildResult Build{.BuildSec = 2.94};
    const std::string Kept = plana::agent::BuildAiChatSwapMessage(Build, 471.0, {});
    CHECK(Kept.find("without a restart; everything carried over.") != std::string::npos);
    CHECK(Kept.find("Times: build 2.9 s, swap 471 ms.") != std::string::npos);
    const std::string Lost = plana::agent::BuildAiChatSwapMessage(Build, 471.0, {"unsaved tuning 'render'"});
    CHECK(Lost.find("could not take back") != std::string::npos);
    CHECK(Lost.find("\n- unsaved tuning 'render'\n") != std::string::npos);
    const std::string Refused = plana::agent::BuildAiChatSwapFailedMessage("two systems have no order");
    CHECK(Refused.find("two systems have no order") != std::string::npos);
    CHECK(Refused.find("the game goes on with the code it had") != std::string::npos);
    CHECK(plana::agent::BuildAiChatBuildFailedMessage({.ExitCode = 3}).find("(no build output)") != std::string::npos);
}

#if !defined(_WIN32)
TEST_CASE("The AI reads the crash report of the run before", "[agent][ai_chat][crash]") {
    const plana::test::ScopedTemporaryDirectory Directory("plana_ai_chat_crash");
    const std::filesystem::path Report = Directory.Path / "plana_20260101_000000_7.txt";
    std::ofstream(Report) << "[FATAL][Crash] access violation\n  #0 plana!Boom (Boom.cpp:12)\n"
                          << std::string(20000, '.');
    const std::string Message = plana::agent::BuildAiChatCrashMessage(Report.string());
    CHECK(Message.find("#0 plana!Boom (Boom.cpp:12)") != std::string::npos);
    CHECK(Message.find(Report.string()) != std::string::npos);
    CHECK(Message.find("engine_rebuild_restart") != std::string::npos);
    CHECK(Message.size() < 14000u);
    CHECK(plana::agent::BuildAiChatCrashMessage({}).find("left no report") != std::string::npos);
}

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
    REQUIRE(plana::agent::WriteAiChatRestartPlan(PlanPath, Plan));

    REQUIRE(setenv("PLANA_REBUILD_COMMAND", "echo 'fake.cpp(3): error C2143: boom'; exit 2", 1) == 0);
    plana::platform::ChildProcess Script;
    REQUIRE(
        Script.Start(plana::agent::BuildRebuildRestartLaunchRequest(RepositoryRoot.string(), PlanPath), {}).has_value()
    );
    std::optional<plana::i32> ExitCode;
    for (plana::i32 Attempt = 0; Attempt < 1500 && !ExitCode.has_value(); ++Attempt) {
        Script.TakeOutputLines();
        Script.TakeErrorLines();
        ExitCode = Script.GetExitCode();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(unsetenv("PLANA_REBUILD_COMMAND") == 0);
    REQUIRE(ExitCode == std::optional<plana::i32>(0));
    for (plana::i32 Attempt = 0; Attempt < 500 && !std::filesystem::exists(Marker); ++Attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(std::filesystem::exists(Marker));

    const std::optional<plana::agent::AiChatRestartInfo> Taken = plana::agent::TakeAiChatRestartResult(PlanPath);
    REQUIRE(Taken.has_value());
    const plana::agent::AiChatRestartInfo Info = Taken.value_or(plana::agent::AiChatRestartInfo{});
    CHECK(Info.BuildExitCode == 2);
    CHECK(Info.BuildLogTail.find("error C2143: boom") != std::string::npos);
    CHECK_FALSE(Info.EngineStopped);
    std::string FirstLogLine;
    std::getline(std::ifstream(Plan.LogPath), FirstLogLine);
    CHECK(FirstLogLine == "fake.cpp(3): error C2143: boom");  // no engine to wait for: the log starts with the build
    std::filesystem::remove_all(Directory);
}
#endif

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

[[nodiscard]] bool Git(const std::filesystem::path& Directory, std::vector<std::string> Arguments) {
    Arguments.insert(
        Arguments.begin(),
        {"-c", "user.name=plana-test", "-c", "user.email=plana-test@example.invalid", "-c", "commit.gpgsign=false"}
    );
    plana::platform::ChildProcess Process;
    if (!Process
             .Start(
                 plana::platform::ProcessLaunchRequest{
                     .ExecutablePath = plana::platform::FindExecutableOnPath("git"),
                     .Arguments = std::move(Arguments),
                 },
                 Directory.string()
             )
             .has_value()) {
        return false;
    }
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < Deadline) {
        Process.TakeOutputLines();
        Process.TakeErrorLines();
        const std::optional<plana::i32> ExitCode = Process.GetExitCode();
        if (ExitCode.has_value()) {
            return *ExitCode == 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

}  // namespace

TEST_CASE("AI chat code checkpoint puts back the files one reply changed", "[agent][ai_chat][undo]") {
    if (plana::platform::FindExecutableOnPath("git").empty()) {
        SKIP("git is not on PATH");
    }
    const std::filesystem::path Root = plana::test::MakeUniqueTemporaryPath("plana_ai_chat_checkpoint");
    const std::filesystem::path Repository = Root / "repo";
    const std::filesystem::path Storage = Root / "undo";
    std::error_code Ignored;
    std::filesystem::remove_all(Root, Ignored);
    std::filesystem::create_directories(Repository);
    REQUIRE(Git(Repository, {"init", "-q"}));
    WriteText(Repository / "committed.txt", "a");
    WriteText(Repository / "dirty.txt", "b");
    WriteText(Repository / "gone.txt", "g");
    REQUIRE(Git(Repository, {"add", "-A"}));
    REQUIRE(Git(Repository, {"commit", "-q", "-m", "base"}));
    WriteText(Repository / "dirty.txt", "b2");  // changed before the reply, not committed

    plana::core::Result<plana::agent::AiChatCodeCheckpoint> Began =
        plana::agent::BeginAiChatCodeCheckpoint(Repository.string(), Storage.string());
    if (!Began) {
        FAIL(Began.error().Message);
    }
    plana::agent::AiChatCodeCheckpoint Checkpoint = *std::move(Began);
    REQUIRE(Checkpoint.DirtyBefore.size() == 1u);

    WriteText(Repository / "committed.txt", "a2");
    WriteText(Repository / "dirty.txt", "b3");
    WriteText(Repository / "new.txt", "n");
    WriteText(Repository / "src" / "Added.cpp", "int Value = 1;");
    std::filesystem::remove(Repository / "gone.txt");
    REQUIRE(plana::agent::FinishAiChatCodeCheckpoint(Checkpoint));
    CHECK_FALSE(Checkpoint.HeadMoved);
    REQUIRE(Checkpoint.Changed.size() == 5u);
    const auto OriginOf = [&Checkpoint](std::string_view Path) {
        const auto Found = std::ranges::find(Checkpoint.Changed, Path, &plana::agent::AiChatChangedFile::Path);
        REQUIRE(Found != Checkpoint.Changed.end());
        return Found->Origin;
    };
    CHECK(OriginOf("committed.txt") == plana::agent::AiChatFileOrigin::Committed);
    CHECK(OriginOf("gone.txt") == plana::agent::AiChatFileOrigin::Committed);
    CHECK(OriginOf("dirty.txt") == plana::agent::AiChatFileOrigin::Saved);
    CHECK(OriginOf("new.txt") == plana::agent::AiChatFileOrigin::Missing);
    CHECK(OriginOf("src/Added.cpp") == plana::agent::AiChatFileOrigin::Missing);

    REQUIRE(plana::agent::WriteAiChatCodeCheckpoints(Storage.string(), {Checkpoint}));
    const std::vector<plana::agent::AiChatCodeCheckpoint> Loaded =
        plana::agent::ReadAiChatCodeCheckpoints(Storage.string());
    REQUIRE(Loaded.size() == 1u);
    REQUIRE(Loaded.front().Changed.size() == 5u);

    WriteText(Repository / "new.txt", "n, edited by the person");
    const plana::agent::AiChatCodeUndoResult Result = plana::agent::UndoAiChatCodeCheckpoint(Loaded.front());
    CHECK(Result.Problems.empty());
    CHECK(Result.Skipped == std::vector<std::string>{"new.txt"});
    CHECK(Result.Restored.size() == 4u);
    CHECK(Result.NeedsRebuild);
    CHECK(ReadText(Repository / "committed.txt") == "a");
    CHECK(ReadText(Repository / "dirty.txt") == "b2");
    CHECK(ReadText(Repository / "gone.txt") == "g");
    CHECK_FALSE(std::filesystem::exists(Repository / "src" / "Added.cpp"));
    CHECK(ReadText(Repository / "new.txt") == "n, edited by the person");

    Began = plana::agent::BeginAiChatCodeCheckpoint(Repository.string(), Storage.string());
    if (!Began) {
        FAIL(Began.error().Message);
    }
    Checkpoint = *std::move(Began);
    WriteText(Repository / "committed.txt", "a3");
    REQUIRE(Git(Repository, {"commit", "-q", "-am", "second"}));
    REQUIRE(plana::agent::FinishAiChatCodeCheckpoint(Checkpoint));
    CHECK(Checkpoint.HeadMoved);
    CHECK_FALSE(plana::agent::UndoAiChatCodeCheckpoint(Checkpoint).Problems.empty());
    CHECK(ReadText(Repository / "committed.txt") == "a3");

    CHECK(plana::agent::IsRebuildFile("engine/core/src/Log.cpp"));
    CHECK(plana::agent::IsRebuildFile("engine/core/CMakeLists.txt"));
    CHECK_FALSE(plana::agent::IsRebuildFile("content/tuning/render.json"));

    const std::filesystem::path NotRepository = Root / "plain";
    std::filesystem::create_directories(NotRepository);
    const plana::core::Result<plana::agent::AiChatCodeCheckpoint> Outside =
        plana::agent::BeginAiChatCodeCheckpoint(NotRepository.string(), Storage.string());
    REQUIRE_FALSE(Outside);
    CHECK(Outside.error().Code == plana::core::ErrorCode::IoFailed);
    CHECK(Outside.error().Message.starts_with("git status failed"));
    WriteText(Root / "occupied", "x");
    const plana::core::Result<void> Blocked =
        plana::agent::WriteAiChatCodeCheckpoints((Root / "occupied").string(), {Checkpoint});
    REQUIRE_FALSE(Blocked);
    CHECK(Blocked.error().Code == plana::core::ErrorCode::IoFailed);
    std::filesystem::remove_all(Root, Ignored);
}
