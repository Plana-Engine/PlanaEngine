// Stand-in for an Agent Client Protocol agent (JSON-RPC 2.0, one message per line on stdin/stdout), used by
// tests/agent/TestAiChat.cpp so CI checks the DevTools AI chat without any AI login. Arguments:
//   --require-login  session/new fails with auth_required until `authenticate` (method "fake-login") succeeds
//   --no-load        does not offer session/load
// session/load replays one earlier exchange. session/prompt answers by the prompt text:
//   contains "please exit": exits with code 3 without answering
//   contains "wait": no answer until session/cancel arrives, then stopReason "cancelled"
//   contains "ask": a session/request_permission (string id "permission-1"); replies "chose <optionId>"
//   contains "fail": a JSON-RPC error
//   contains "show setup": replies with the cwd and MCP servers it was given
//   anything else: streamed "Echo: <text>", one engine tool call with its result, then end_turn
#include <cstdint>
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
    plana::core::Json SessionSetup = plana::core::Json::MakeObject();
    // JSON-RPC id of a prompt still waiting for cancel or a permission answer.
    plana::core::Json OpenPromptId;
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

// Returns false when the agent should exit.
bool HandlePrompt(FakeAgentState& State, const plana::core::Json& Id, const plana::core::Json& Params) {
    std::string Text;
    for (const plana::core::Json& Block : Params["prompt"].Elements()) {
        Text += Block.StringOr("text");
    }
    if (Text.find("please exit") != std::string::npos) {
        return false;
    }
    if (Text.find("wait") != std::string::npos) {
        State.OpenPromptId = Id;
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
        Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", -32603}, {"message", "Fake failure"}}}});
    } else if (Text.find("show setup") != std::string::npos) {
        SayText(plana::core::ToCompactJsonText(State.SessionSetup));
        Respond(Id, {{"stopReason", "end_turn"}});
    } else {
        AnswerEcho(Id, Text);
    }
    return true;
}

void HandleRequest(
    FakeAgentState& State,
    const std::string& Method,
    const plana::core::Json& Id,
    const plana::core::Json& Params
) {
    if (Method == "initialize") {
        Respond(
            Id,
            {{"protocolVersion", 1},
             {"agentCapabilities", {{"loadSession", State.OfferLoad}}},
             {"agentInfo", {{"name", "fake-agent"}, {"title", "Fake Agent"}, {"version", "1.0"}}},
             {"authMethods", {{{"id", "fake-login"}, {"name", "Fake login"}}}}}
        );
    } else if (Method == "authenticate") {
        State.LoggedIn = Params.StringOr("methodId") == "fake-login";
        Respond(Id, plana::core::Json::MakeObject());
    } else if (Method == "session/new") {
        if (State.RequireLogin && !State.LoggedIn) {
            Emit(
                {{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", -32000}, {"message", "Authentication required"}}}}
            );
            return;
        }
        State.SessionSetup = Params;
        Respond(Id, {{"sessionId", "fake-session-1"}, {"modes", ModeState()}});
    } else if (Method == "session/load") {
        State.SessionSetup = Params;
        Update(
            {{"sessionUpdate", "user_message_chunk"},
             {"content", {{"type", "text"}, {"text", "[Plana DevTools] game=none\n\nearlier question"}}}}
        );
        SayText("earlier answer");
        Respond(Id, {{"modes", ModeState()}});
    } else if (Method == "session/set_mode") {
        Respond(Id, plana::core::Json::MakeObject());
        Update({{"sessionUpdate", "current_mode_update"}, {"currentModeId", Params.StringOr("modeId")}});
    } else {
        Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", -32601}, {"message", "Method not found"}}}});
    }
}

// The client's answer to the permission request.
void HandlePermissionAnswer(FakeAgentState& State, const plana::core::Json& Message) {
    const plana::core::Json& Outcome = Message["result"]["outcome"];
    if (Outcome.StringOr("outcome") == "selected") {
        SayText("chose " + Outcome.StringOr("optionId"));
        Respond(State.OpenPromptId, {{"stopReason", "end_turn"}});
    } else {
        Respond(State.OpenPromptId, {{"stopReason", "cancelled"}});
    }
    State.OpenPromptId = nullptr;
}

std::int32_t RunFakeAgent(std::int32_t ArgumentCount, char** Arguments) {
    FakeAgentState State;
    for (std::int32_t Index = 1; Index < ArgumentCount; ++Index) {
        const std::string_view Argument(Arguments[Index]);
        State.RequireLogin = State.RequireLogin || Argument == "--require-login";
        State.OfferLoad = State.OfferLoad && Argument != "--no-load";
    }
    std::cerr << "fake agent: ready\n" << std::flush;

    std::string Line;
    while (std::getline(std::cin, Line)) {
        if (!Line.empty() && Line.back() == '\r') {
            Line.pop_back();
        }
        const plana::core::Json Message = plana::core::Json::Parse(Line).value_or(plana::core::Json());
        if (!Message.IsObject()) {
            std::cerr << "fake agent: input is not JSON\n" << std::flush;
            continue;
        }
        const std::string Method = Message.StringOr("method");
        const plana::core::Json& Id = Message["id"];
        const plana::core::Json& Params = Message["params"];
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
    try {
        return RunFakeAgent(ArgumentCount, Arguments);
    } catch (...) {
        return 2;
    }
}
