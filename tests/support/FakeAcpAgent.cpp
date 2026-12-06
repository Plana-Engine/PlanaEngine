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
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace {

struct FakeAgentState {
    bool RequireLogin = false;
    bool LoggedIn = false;
    bool OfferLoad = true;
    nlohmann::json SessionSetup = nlohmann::json::object();
    // JSON-RPC id of a prompt still waiting for cancel or a permission answer.
    nlohmann::json OpenPromptId;
};

void Emit(const nlohmann::json& Message) {
    std::cout << Message.dump() << '\n' << std::flush;
}

void Respond(const nlohmann::json& Id, nlohmann::json Result) {
    Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"result", std::move(Result)}});
}

void Update(nlohmann::json Update) {
    Emit(
        {{"jsonrpc", "2.0"},
         {"method", "session/update"},
         {"params", {{"sessionId", "fake-session-1"}, {"update", std::move(Update)}}}}
    );
}

void SayText(const std::string& Text) {
    Update({{"sessionUpdate", "agent_message_chunk"}, {"content", {{"type", "text"}, {"text", Text}}}});
}

nlohmann::json ModeState() {
    return nlohmann::json::parse(
        R"({"currentModeId":"default","availableModes":[{"id":"default","name":"Ask"},)"
        R"({"id":"acceptEdits","name":"Accept edits"}]})"
    );
}

void AnswerEcho(const nlohmann::json& Id, const std::string& Text) {
    const std::string Reply = "Echo: " + Text;
    const std::size_t Half = Reply.size() / 2u;
    SayText(Reply.substr(0, Half));
    SayText(Reply.substr(Half));
    Update(
        nlohmann::json::parse(
            R"({"sessionUpdate":"tool_call","toolCallId":"call_1","title":"mcp__plana__world_query","kind":"other",)"
            R"("status":"pending","rawInput":{"include_components":false}})"
        )
    );
    Update(
        nlohmann::json::parse(
            R"({"sessionUpdate":"tool_call_update","toolCallId":"call_1","status":"completed",)"
            R"("content":[{"type":"content","content":{"type":"text","text":"{\"entity_count\": 3}"}}]})"
        )
    );
    Respond(Id, {{"stopReason", "end_turn"}});
}

// Returns false when the agent should exit.
bool HandlePrompt(FakeAgentState& State, const nlohmann::json& Id, const nlohmann::json& Params) {
    std::string Text;
    for (const nlohmann::json& Block : Params.value("prompt", nlohmann::json::array())) {
        Text += Block.value("text", "");
    }
    if (Text.find("please exit") != std::string::npos) {
        return false;
    }
    if (Text.find("wait") != std::string::npos) {
        State.OpenPromptId = Id;
    } else if (Text.find("ask") != std::string::npos) {
        State.OpenPromptId = Id;
        Emit(
            nlohmann::json::parse(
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
        SayText(State.SessionSetup.dump());
        Respond(Id, {{"stopReason", "end_turn"}});
    } else {
        AnswerEcho(Id, Text);
    }
    return true;
}

void HandleRequest(
    FakeAgentState& State,
    const std::string& Method,
    const nlohmann::json& Id,
    const nlohmann::json& Params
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
        State.LoggedIn = Params.value("methodId", "") == "fake-login";
        Respond(Id, nlohmann::json::object());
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
        Respond(Id, nlohmann::json::object());
        Update({{"sessionUpdate", "current_mode_update"}, {"currentModeId", Params.value("modeId", "")}});
    } else {
        Emit({{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", -32601}, {"message", "Method not found"}}}});
    }
}

// The client's answer to the permission request.
void HandlePermissionAnswer(FakeAgentState& State, const nlohmann::json& Message) {
    const nlohmann::json Outcome =
        Message.value("result", nlohmann::json::object()).value("outcome", nlohmann::json::object());
    if (Outcome.value("outcome", "") == "selected") {
        SayText("chose " + Outcome.value("optionId", ""));
        Respond(State.OpenPromptId, {{"stopReason", "end_turn"}});
    } else {
        Respond(State.OpenPromptId, {{"stopReason", "cancelled"}});
    }
    State.OpenPromptId = nullptr;
}

plana::i32 RunFakeAgent(plana::i32 ArgumentCount, char** Arguments) {
    FakeAgentState State;
    for (plana::i32 Index = 1; Index < ArgumentCount; ++Index) {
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
        const nlohmann::json Message = nlohmann::json::parse(Line, nullptr, false);
        if (!Message.is_object()) {
            std::cerr << "fake agent: input is not JSON\n" << std::flush;
            continue;
        }
        const std::string Method = Message.value("method", "");
        const nlohmann::json Id = Message.value("id", nlohmann::json());
        const nlohmann::json Params = Message.value("params", nlohmann::json::object());
        if (Method.empty()) {
            if (Id == "permission-1" && !State.OpenPromptId.is_null()) {
                HandlePermissionAnswer(State, Message);
            }
        } else if (Method == "session/cancel") {
            if (!State.OpenPromptId.is_null()) {
                Respond(State.OpenPromptId, {{"stopReason", "cancelled"}});
                State.OpenPromptId = nullptr;
            }
        } else if (Method == "session/prompt") {
            if (!HandlePrompt(State, Id, Params)) {
                return 3;
            }
        } else if (!Id.is_null()) {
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
