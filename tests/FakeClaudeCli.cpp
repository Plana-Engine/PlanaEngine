// Stand-in for the Claude Code CLI in print mode with stream-json input and output, used by tests/TestAiChat.cpp so
// CI checks the DevTools AI chat without a Claude login. Reads one JSON message per stdin line and answers:
//   text containing "wait": no answer until an interrupt control request arrives, then an interrupted result
//   text containing "fail": a failed result
//   text containing "ask": a can_use_tool permission request for Bash `echo hi`; the answer decides the reply
//   (success "allowed: <command>", or failed result "denied: <message>")
//   text equal to "exit": exits with code 3 without answering
//   anything else: streamed reply "Echo: <text>", one engine tool call and its result, then a success result
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

namespace {

void Emit(const nlohmann::json& Message) {
    std::cout << Message.dump() << '\n' << std::flush;
}

void EmitResult(bool Failed, const std::string& Subtype, const std::string& Text) {
    Emit(
        {{"type", "result"},
         {"subtype", Subtype},
         {"is_error", Failed},
         {"result", Text},
         {"session_id", "fake-session"}}
    );
}

void AnswerTurn(const std::string& Text) {
    const std::string Reply = "Echo: " + Text;
    const std::size_t Half = Reply.size() / 2u;
    for (const std::string& Part : {Reply.substr(0, Half), Reply.substr(Half)}) {
        nlohmann::json Event = nlohmann::json::parse(
            R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta"}}})"
        );
        Event["event"]["delta"]["text"] = Part;
        Emit(Event);
    }
    nlohmann::json Assistant = nlohmann::json::parse(R"({"type":"assistant","message":{"role":"assistant"}})");
    Assistant["message"]["content"] = nlohmann::json::array({{{"type", "text"}, {"text", Reply}}});
    Emit(Assistant);
    Emit(
        nlohmann::json::parse(
            R"({"type":"assistant","message":{"role":"assistant","content":[{"type":"tool_use","id":"tool_1",)"
            R"("name":"mcp__plana__world_query","input":{"include_components":false}}]}})"
        )
    );
    Emit(
        nlohmann::json::parse(
            R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"tool_1",)"
            R"("is_error":false,"content":[{"type":"text","text":"{\"entity_count\": 3}"}]}]}})"
        )
    );
    EmitResult(false, "success", Reply);
}

int RunFakeCli(int ArgumentCount, char** Arguments) {
    nlohmann::json ArgumentList = nlohmann::json::array();
    for (int Index = 1; Index < ArgumentCount; ++Index) {
        ArgumentList.push_back(Arguments[Index]);
    }
    Emit(
        {{"type", "system"},
         {"subtype", "init"},
         {"session_id", "fake-session"},
         {"model", "fake-model"},
         {"mcp_servers", {{{"name", "plana"}, {"status", "connected"}}}},
         {"fake_arguments", ArgumentList}}
    );

    bool Waiting = false;
    std::string Line;
    while (std::getline(std::cin, Line)) {
        if (!Line.empty() && Line.back() == '\r') {
            Line.pop_back();
        }
        const nlohmann::json Message = nlohmann::json::parse(Line, nullptr, false);
        if (!Message.is_object()) {
            std::cerr << "fake claude: input is not JSON\n" << std::flush;
            continue;
        }
        const std::string Type = Message.value("type", "");
        if (Type == "control_response") {
            const nlohmann::json Response = Message.value("response", nlohmann::json::object());
            if (Response.value("request_id", "") == "permission_1") {
                const nlohmann::json Decision = Response.value("response", nlohmann::json::object());
                if (Decision.value("behavior", "") == "allow") {
                    EmitResult(false, "success", "allowed: " + Decision["updatedInput"].value("command", ""));
                } else {
                    EmitResult(true, "error_during_execution", "denied: " + Decision.value("message", ""));
                }
            }
            continue;
        }
        if (Type == "control_request") {
            if (Waiting && Message["request"].value("subtype", "") == "interrupt") {
                Waiting = false;
                EmitResult(true, "error_during_execution", "Interrupted by user");
            }
            continue;
        }
        if (Type != "user") {
            continue;
        }
        const std::string Text = Message["message"]["content"][0].value("text", "");
        if (Text == "exit") {
            return 3;
        }
        if (Text.find("wait") != std::string::npos) {
            Waiting = true;
        } else if (Text.find("ask") != std::string::npos) {
            Emit(
                nlohmann::json::parse(
                    R"({"type":"control_request","request_id":"permission_1","request":{"subtype":"can_use_tool",)"
                    R"("tool_name":"Bash","input":{"command":"echo hi"},"description":"Say hi"}})"
                )
            );
        } else if (Text.find("fail") != std::string::npos) {
            EmitResult(true, "error_during_execution", "Fake failure");
        } else {
            AnswerTurn(Text);
        }
    }
    return 0;
}

}  // namespace

int main(int ArgumentCount, char** Arguments) {
    try {
        return RunFakeCli(ArgumentCount, Arguments);
    } catch (...) {
        return 2;
    }
}
