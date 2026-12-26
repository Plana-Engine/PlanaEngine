// Stand-in for an Agent Client Protocol agent (JSON-RPC 2.0, one message per line on stdin/stdout), used by
// tests/agent/TestAiChat.cpp so CI checks the Editor AI chat without any AI login. Arguments:
//   --require-login  session/new and session/load fail with auth_required until `authenticate` (method "fake-login")
//   succeeds
//   --account-file <path>  opens a session without an account, but says "unauthenticated" until the file exists; its
//                    sign-in is this same command with --sign-in added, which writes the file
//   --no-load        does not offer session/load
//   --fail-load      session/load fails, as when the network is down
//   --no-http-mcp    takes no MCP server over HTTP
//   --system-prompt  takes the client's instructions as a system prompt
//   --takes-over PID  ends at once, as an Editor that cannot open its scene
//   --log FILE       writes each request's method there, a prompt's text and the answer to a permission question too
// session/load replays one earlier exchange. session/prompt answers by the prompt text:
//   contains "please exit": exits with code 3 without answering
//   contains "wait": no answer until session/cancel arrives, then stopReason "cancelled"
//   contains "ask many": as "ask", with five options
//   contains "ask": a session/request_permission (string id "permission-1"); replies "chose <optionId>"
//   contains "fail": a JSON-RPC error
//   contains "in steps": says what it does, calls two tools (the second fails), then answers; reports its context use
//   contains "show setup": replies with the cwd and MCP servers it was given
//   anything else: streamed "Echo: <text>", one engine tool call with its result, then end_turn
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

#include "TestJsonText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"

namespace {

struct FakeAgentState {
    bool RequireLogin = false;
    bool LoggedIn = false;
    bool OfferLoad = true;
    bool FailLoad = false;
    bool TakeSystemPrompt = false;
    bool TakeHttpMcp = true;
    std::string AccountFile;
    plana::core::Json SessionSetup = plana::core::Json::MakeObject();
    plana::core::Json OpenPromptId;
    std::string LogPath;

    void Log(const std::string& Text) const {
        if (!LogPath.empty()) {
            std::ofstream(LogPath, std::ios::app) << Text << '\n';
        }
    }
};

void Emit(const plana::core::Json& Message) {
    std::cout << plana::core::ToCompactJsonText(Message) << '\n' << std::flush;
}

void Respond(const plana::core::Json& Id, plana::core::Json Result) {
    Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"result", std::move(Result)}});
}

void Update(plana::core::Json Update) {
    Emit(
        {{"jsonrpc", "2.0"},
         {"method", "session/update"},
         {"params", {{"sessionId", "fake-session-1"}, {"update", std::move(Update)}}}}
    );
}

void SayText(const std::string& Text) {
    Update({{"sessionUpdate", "agent_message_chunk"}, {"content", {{"type", "text"}, {"text", Text}}}});
}

plana::core::Json ModeState() {
    return plana::test::ParseJsonText(
        R"({"currentModeId":"default","availableModes":[{"id":"default","name":"Ask"},)"
        R"({"id":"acceptEdits","name":"Accept edits"}]})"
    );
}

void AnswerEcho(const plana::core::Json& Id, const std::string& Text) {
    const std::string Reply = "Echo: " + Text;
    const std::size_t Half = Reply.size() / 2u;
    SayText(Reply.substr(0, Half));
    SayText(Reply.substr(Half));
    Update(
        plana::test::ParseJsonText(
            R"({"sessionUpdate":"tool_call","toolCallId":"call_1","title":"mcp__plana__world_query","kind":"other",)"
            R"("status":"pending","rawInput":{"include_components":false}})"
        )
    );
    Update(
        plana::test::ParseJsonText(
            R"({"sessionUpdate":"tool_call_update","toolCallId":"call_1","status":"completed",)"
            R"("content":[{"type":"content","content":{"type":"text","text":"{\"entity_count\": 3}"}}]})"
        )
    );
    Respond(Id, {{"stopReason", "end_turn"}});
}

void CallTool(const std::string& Id, const std::string& Title, const std::string& Status, const std::string& Output) {
    Update({{"sessionUpdate", "tool_call"}, {"toolCallId", Id}, {"title", Title}, {"status", "pending"}});
    Update({{"sessionUpdate", "tool_call_update"}, {"toolCallId", Id}, {"status", Status}, {"rawOutput", Output}});
}

void AnswerInSteps(const plana::core::Json& Id) {
    SayText("I will look at the scene first.");
    CallTool("step_1", "mcp__plana__world_query", "completed", "3 entities");
    SayText("Now I will move the box.");
    CallTool("step_2", "mcp__plana__entity_patch", "failed", "no such entity");
    SayText("The box is gone from the scene, so nothing was moved.");
    Update({{"sessionUpdate", "usage_update"}, {"used", 90000}, {"size", 200000}});
    Respond(Id, {{"stopReason", "end_turn"}});
}

bool HandlePrompt(FakeAgentState& State, const plana::core::Json& Id, const plana::core::Json& Params) {
    std::string Text;
    for (const plana::core::Json& Block : Params["prompt"].Elements()) {
        Text += Block.StringOr("text");
    }
    State.Log("prompt " + Text);
    if (Text.find("please exit") != std::string::npos) {
        return false;
    }
    if (Text.find("wait") != std::string::npos) {
        State.OpenPromptId = Id;
    } else if (Text.find("ask many") != std::string::npos) {
        State.OpenPromptId = Id;
        Emit(
            plana::test::ParseJsonText(
                R"({"jsonrpc":"2.0","id":"permission-1","method":"session/request_permission","params":{)"
                R"("sessionId":"fake-session-1","toolCall":{"toolCallId":"call_3","title":"Pick one"},"options":[)"
                R"({"optionId":"one","name":"One","kind":"allow_once"},)"
                R"({"optionId":"two","name":"Two","kind":"allow_once"},)"
                R"({"optionId":"three","name":"Three","kind":"allow_once"},)"
                R"({"optionId":"four","name":"Four","kind":"allow_once"},)"
                R"({"optionId":"five","name":"Five","kind":"reject_once"}]}})"
            )
        );
    } else if (Text.find("ask") != std::string::npos) {
        State.OpenPromptId = Id;
        Emit(
            plana::test::ParseJsonText(
                R"({"jsonrpc":"2.0","id":"permission-1","method":"session/request_permission","params":{)"
                R"("sessionId":"fake-session-1","toolCall":{"toolCallId":"call_2","title":"Run echo hi",)"
                R"("rawInput":{"command":"echo hi"}},"options":[)"
                R"({"optionId":"allow-once","name":"Allow","kind":"allow_once"},)"
                R"({"optionId":"allow-always","name":"Always allow","kind":"allow_always"},)"
                R"({"optionId":"reject-once","name":"Reject","kind":"reject_once"}]}})"
            )
        );
    } else if (Text.find("fail") != std::string::npos) {
        Emit(
            {{"jsonrpc", "2.0"},
             {"id", Id},
             {"error", {{"code", -32603}, {"message", "Fake failure"}, {"data", {{"details", "no reason"}}}}}}
        );
    } else if (Text.find("in steps") != std::string::npos) {
        AnswerInSteps(Id);
    } else if (Text.find("show setup") != std::string::npos) {
        SayText(plana::core::ToCompactJsonText(State.SessionSetup));
        Respond(Id, {{"stopReason", "end_turn"}});
    } else {
        AnswerEcho(Id, Text);
    }
    return true;
}

plana::core::Json MakeSignInMethods(const FakeAgentState& State, const plana::core::Json& InitializeParams) {
    if (State.AccountFile.empty()) {
        return plana::test::ParseJsonText(
            R"([{"id":"fake-key","name":"API key"},{"id":"fake-login","name":"Fake login"}])"
        );
    }
    if (InitializeParams["clientCapabilities"]["auth"]["terminal"] != true) {
        return plana::core::Json::MakeArray();
    }
    return plana::test::ParseJsonText(
        R"([{"id":"fake-program","name":"Fake account","type":"terminal","args":["--sign-in"]}])"
    );
}

void HandleRequest(
    FakeAgentState& State,
    const std::string& Method,
    const plana::core::Json& Id,
    const plana::core::Json& Params
) {
    if (Method == "initialize") {
        plana::core::Json Capabilities{
            {"loadSession", State.OfferLoad},
            {"mcpCapabilities", {{"http", State.TakeHttpMcp}, {"sse", false}}},
        };
        if (State.TakeSystemPrompt) {
            Capabilities["sessionCapabilities"]["systemPrompt"] = plana::core::Json::MakeObject();
        }
        Respond(
            Id,
            {{"protocolVersion", 1},
             {"agentCapabilities", std::move(Capabilities)},
             {"agentInfo", {{"name", "fake-agent"}, {"title", "Fake Agent"}, {"version", "1.0"}}},
             {"authMethods", MakeSignInMethods(State, Params)}}
        );
    } else if (Method == "authenticate") {
        State.LoggedIn = Params.StringOr("methodId") == "fake-login";
        Respond(Id, plana::core::Json::MakeObject());
    } else if (Method.starts_with("session/") && State.RequireLogin && !State.LoggedIn) {
        Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", -32000}, {"message", "Authentication required"}}}});
    } else if (Method == "session/new") {
        State.SessionSetup = Params;
        Respond(Id, {{"sessionId", "fake-session-1"}, {"modes", ModeState()}});
        if (!State.AccountFile.empty()) {
            const bool HasAccount = std::filesystem::exists(State.AccountFile);
            Emit(
                {{"jsonrpc", "2.0"},
                 {"method", "auth/status_update"},
                 {"params", {{"state", HasAccount ? "authenticated" : "unauthenticated"}}}}
            );
        }
    } else if (Method == "session/load" && State.FailLoad) {
        Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", -32603}, {"message", "No network"}}}});
    } else if (Method == "session/load") {
        State.SessionSetup = Params;
        Update(
            {{"sessionUpdate", "user_message_chunk"},
             {"content", {{"type", "text"}, {"text", "[Plana Editor] game=none\n\nearlier question"}}}}
        );
        CallTool("earlier_1", "mcp__plana__world_query", "completed", "3 entities");
        SayText("earlier answer");
        Respond(Id, {{"modes", ModeState()}});
    } else if (Method == "session/set_mode") {
        Respond(Id, plana::core::Json::MakeObject());
        Update({{"sessionUpdate", "current_mode_update"}, {"currentModeId", Params.StringOr("modeId")}});
    } else {
        Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", -32601}, {"message", "Method not found"}}}});
    }
}

void HandlePermissionAnswer(FakeAgentState& State, const plana::core::Json& Message) {
    const plana::core::Json& Outcome = Message["result"]["outcome"];
    if (Outcome.StringOr("outcome") == "selected") {
        State.Log("chose " + Outcome.StringOr("optionId"));
        SayText("chose " + Outcome.StringOr("optionId"));
        Respond(State.OpenPromptId, {{"stopReason", "end_turn"}});
    } else {
        Respond(State.OpenPromptId, {{"stopReason", "cancelled"}});
    }
    State.OpenPromptId = nullptr;
}

std::int32_t RunFakeAgent(std::int32_t ArgumentCount, char** Arguments) {
    FakeAgentState State;
    bool SignIn = false;
    for (std::int32_t Index = 1; Index < ArgumentCount; ++Index) {
        const std::string_view Argument(Arguments[Index]);
        State.RequireLogin = State.RequireLogin || Argument == "--require-login";
        State.OfferLoad = State.OfferLoad && Argument != "--no-load";
        State.FailLoad = State.FailLoad || Argument == "--fail-load";
        State.TakeSystemPrompt = State.TakeSystemPrompt || Argument == "--system-prompt";
        if (Argument == "--takes-over") {
            return 1;
        }
        State.TakeHttpMcp = State.TakeHttpMcp && Argument != "--no-http-mcp";
        SignIn = SignIn || Argument == "--sign-in";
        if (Argument == "--account-file" && Index + 1 < ArgumentCount) {
            State.AccountFile = Arguments[++Index];
        }
        if (Argument == "--log" && Index + 1 < ArgumentCount) {
            State.LogPath = Arguments[Index + 1];
        }
    }
    if (SignIn) {
        return std::ofstream(State.AccountFile) << "signed in" ? 0 : 1;
    }
    std::cerr << "fake agent: ready\n" << std::flush;

    std::string Line;
    while (std::getline(std::cin, Line)) {
        if (!Line.empty() && Line.back() == '\r') {
            Line.pop_back();
        }
        const plana::core::Result<plana::core::Json> Parsed = plana::core::Json::Parse(Line);
        const plana::core::Json Message = Parsed ? *Parsed : plana::core::Json();
        if (!Message.IsObject()) {
            std::cerr << "fake agent: input is not JSON\n" << std::flush;
            continue;
        }
        const std::string Method = Message.StringOr("method");
        const plana::core::Json& Id = Message["id"];
        const plana::core::Json& Params = Message["params"];
        if (!Method.empty()) {
            State.Log(Method);
        }
        if (Method.empty()) {
            if (Id == "permission-1" && !State.OpenPromptId.IsNull()) {
                HandlePermissionAnswer(State, Message);
            }
        } else if (Method == "session/cancel") {
            if (!State.OpenPromptId.IsNull()) {
                Respond(State.OpenPromptId, {{"stopReason", "cancelled"}});
                State.OpenPromptId = nullptr;
            }
        } else if (Method == "session/prompt") {
            if (!HandlePrompt(State, Id, Params)) {
                return 3;
            }
        } else if (!Id.IsNull()) {
            HandleRequest(State, Method, Id, Params);
        }
    }
    return 0;
}

}  // namespace

int main(int ArgumentCount, char** Arguments) {
    return RunFakeAgent(ArgumentCount, Arguments);
}
