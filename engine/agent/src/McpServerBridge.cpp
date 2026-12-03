#include "plana/agent/McpServerBridge.h"

#include <charconv>
#include <format>
#include <iostream>
#include <string>
#include <string_view>

#include "plana/agent/AgentIpcClient.h"

namespace plana::agent {

namespace {

constexpr const char* DefaultMcpProtocolVersion = "2024-11-05";

// Sent once in the MCP initialize result so every agent places and orients entities with the same axes
// (AGENTS.md rule 16).
constexpr const char* AgentConventionText =
    "PlanaEngine axis convention: right-handed, +Y up, units in meters. Every entity, cameras included, faces its "
    "local +Z axis; its right is local -X and its up is local +Y. 'In front of X by 2 m' = X.position + 2 * "
    "(X.rotation * (0, 0, 1)). Rotations are quaternions [w, x, y, z]; a yaw of +90 deg about +Y turns +Z toward +X. "
    "look_at turns local +Z toward the target. Positions are WorldPos64 [x, y, z] in meters. A SpotLight shines "
    "along its entity's local +Z (aim it with look_at); a PointLight lights every direction within range_m. "
    "Light units are physical (lux / lumens / nits): DirectionalLight.illuminance_lux (direct sun ~ 100000, "
    "moonlight ~ 0.3), PointLight / SpotLight.intensity_lm (60 W bulb ~ 800, stage moving head ~ 30000; a spot's "
    "cone never changes its brightness), Environment.sky_luminance_nits. Overall image brightness is the camera's "
    "Camera.exposure_ev100 (sunny day ~ 14.5, indoor ~ 8, night stage ~ 5; higher = darker): keep lights at "
    "real-world values and change the exposure, not the lights, to brighten or darken a shot. "
    "Each tool description ends with its kind: [query] only reads; [edit] changes the world and scene.save keeps "
    "exactly the changed fields; [control] drives the running engine (stepping, timeline, tuning, files) and "
    "scene.save never keeps it. Save only when the user asks.";

nlohmann::json MakeMcpResult(const nlohmann::json& Id, nlohmann::json Result) {
    return nlohmann::json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"result", std::move(Result)},
    };
}

nlohmann::json MakeMcpError(const nlohmann::json& Id, int Code, std::string_view Message) {
    return nlohmann::json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"error",
         {
             {"code", Code},
             {"message", std::string(Message)},
         }},
    };
}

bool ReadNextMcpMessage(std::istream& Input, std::string& OutPayload, bool& OutUseContentLength) {
    OutPayload.clear();
    OutUseContentLength = false;

    std::string Line;
    while (std::getline(Input, Line)) {
        if (!Line.empty() && Line.back() == '\r') {
            Line.pop_back();
        }
        if (Line.empty()) {
            continue;
        }

        if (Line.starts_with("Content-Length:") || Line.starts_with("content-length:") ||
            Line.starts_with("Content-Type:") || Line.starts_with("content-type:")) {
            usize ContentLen = 0;
            bool HasContentLen = false;

            const auto TryParseContentLengthLine = [&](std::string_view HdrLine) -> bool {
                if (!HdrLine.starts_with("Content-Length:") && !HdrLine.starts_with("content-length:")) {
                    return true;
                }
                const usize Colon = HdrLine.find(':');
                std::string_view LenView = HdrLine.substr(Colon + 1);
                while (!LenView.empty() && (LenView.front() == ' ' || LenView.front() == '\t')) {
                    LenView.remove_prefix(1);
                }
                constexpr usize MaxFrameBytes = 64ULL * 1024ULL * 1024ULL;
                const auto [Ptr, Ec] = std::from_chars(LenView.data(), LenView.data() + LenView.size(), ContentLen);
                if (Ec != std::errc{} || ContentLen > MaxFrameBytes) {
                    return false;
                }
                HasContentLen = true;
                return true;
            };

            if (!TryParseContentLengthLine(Line)) {
                return false;
            }

            // Consume remaining HTTP-style headers up to blank line.
            std::string HeaderLine;
            while (std::getline(Input, HeaderLine)) {
                if (!HeaderLine.empty() && HeaderLine.back() == '\r') {
                    HeaderLine.pop_back();
                }
                if (HeaderLine.empty()) {
                    break;
                }
                if (!TryParseContentLengthLine(HeaderLine)) {
                    return false;
                }
            }

            if (!HasContentLen) {
                return false;
            }

            OutPayload.resize(ContentLen);
            if (ContentLen > 0 && !Input.read(OutPayload.data(), static_cast<std::streamsize>(ContentLen))) {
                return false;
            }
            OutUseContentLength = true;
            return true;
        }

        OutPayload = std::move(Line);
        OutUseContentLength = false;
        return true;
    }

    return false;
}

}  // namespace

McpServerBridge::McpServerBridge(AgentDispatcher& InDispatcher)
    : LocalDispatcher(&InDispatcher)
    , ToolCatalog(InDispatcher.BuildToolCatalog()) {}

McpServerBridge::McpServerBridge(AgentIpcClient& InRemoteClient)
    : RemoteClient(&InRemoteClient)
    , ToolCatalog(AgentDispatcher::BuildDefaultToolCatalog()) {}

nlohmann::json McpServerBridge::HandleMessage(const nlohmann::json& Message) {
    if (!Message.is_object()) {
        return MakeMcpError(nullptr, -32600, "Invalid JSON-RPC message");
    }

    const bool HasId = Message.contains("id");
    const nlohmann::json IdVal = HasId ? Message["id"] : nlohmann::json(nullptr);

    if (!Message.contains("method") || !Message["method"].is_string()) {
        return HasId ? MakeMcpError(IdVal, -32600, "Missing 'method' string") : nlohmann::json{};
    }

    const auto& Method = Message["method"].get_ref<const std::string&>();
    const nlohmann::json Params =
        (Message.contains("params") && Message["params"].is_object()) ? Message["params"] : nlohmann::json::object();

    // Standard MCP notifications do not emit responses.
    if (!HasId || Method.starts_with("notifications/")) {
        if (Method == "notifications/initialized") {
            InitializedHandshake = true;
        }
        return nlohmann::json{};
    }

    if (Method == "initialize") {
        return HandleInitialize(IdVal, Params);
    }
    if (Method == "ping") {
        return MakeMcpResult(IdVal, nlohmann::json::object());
    }
    if (Method == "tools/list") {
        return HandleToolsList(IdVal);
    }
    if (Method == "tools/call") {
        return HandleToolsCall(IdVal, Params);
    }

    // Convenience: also permit directPlana RPC method calls over the same channel.
    if (LocalDispatcher != nullptr) {
        return LocalDispatcher->ExecuteRequest(Message);
    }
    return MakeMcpError(IdVal, -32601, std::format("Method '{}' not found", Method));
}

int McpServerBridge::RunStreamLoop(std::istream& Input, std::ostream& Output) {
    std::string RawPayload;
    bool UseContentLength = false;

    while (ReadNextMcpMessage(Input, RawPayload, UseContentLength)) {
        const nlohmann::json Parsed = nlohmann::json::parse(RawPayload, nullptr, false);
        nlohmann::json Response;
        if (Parsed.is_discarded()) {
            Response = MakeMcpError(nullptr, -32700, "JSON parse error");
        } else {
            Response = HandleMessage(Parsed);
        }

        if (!Response.is_null()) {
            const std::string Body = Response.dump();
            if (UseContentLength) {
                Output << "Content-Length: " << Body.size() << "\r\n\r\n" << Body;
            } else {
                Output << Body << '\n';
            }
            Output.flush();
        }

        if (LocalDispatcher != nullptr && LocalDispatcher->IsShutdownRequested()) {
            break;
        }
    }

    return 0;
}

nlohmann::json McpServerBridge::HandleInitialize(const nlohmann::json& Id, const nlohmann::json& Params) {
    InitializedHandshake = true;
    std::string NegotiatedVersion = DefaultMcpProtocolVersion;
    if (Params.contains("protocolVersion") && Params["protocolVersion"].is_string()) {
        NegotiatedVersion = Params["protocolVersion"].get<std::string>();
    }

    return MakeMcpResult(
        Id,
        nlohmann::json{
            {"protocolVersion", NegotiatedVersion},
            {"capabilities",
             {
                 {"tools", {{"listChanged", false}}},
             }},
            {"serverInfo",
             {
                 {"name", "plana-engine"},
                 {"version", "0.2.0"},
             }},
            {"instructions", std::string(AgentConventionText)},
        }
    );
}

nlohmann::json McpServerBridge::HandleToolsList(const nlohmann::json& Id) const {
    nlohmann::json ToolsArray = nlohmann::json::array();
    for (const AgentToolSpec& Spec : ToolCatalog) {
        ToolsArray.push_back({
            {"name", Spec.McpName},
            {"description", Spec.Description},
            {"inputSchema", Spec.InputSchema},
            {"annotations",
             {
                 {"readOnlyHint", Spec.Kind == AgentToolKind::Query},
                 {"destructiveHint", Spec.Kind != AgentToolKind::Query},
             }},
        });
    }
    return MakeMcpResult(Id, nlohmann::json{{"tools", std::move(ToolsArray)}});
}

nlohmann::json McpServerBridge::HandleToolsCall(const nlohmann::json& Id, const nlohmann::json& Params) {
    if (!Params.contains("name") || !Params["name"].is_string()) {
        return MakeMcpError(Id, -32602, "tools/call requires string parameter 'name'");
    }

    const auto& ToolName = Params["name"].get_ref<const std::string&>();
    const nlohmann::json Arguments = (Params.contains("arguments") && Params["arguments"].is_object())
        ? Params["arguments"]
        : nlohmann::json::object();

    nlohmann::json ToolResult;
    bool IsError = false;
    std::string ErrorMessage;

    if (LocalDispatcher != nullptr) {
        int ErrCode = 0;
        if (!LocalDispatcher->InvokeMethod(ToolName, Arguments, ToolResult, ErrCode, ErrorMessage)) {
            IsError = true;
        }
    } else if (RemoteClient != nullptr) {
        if (ToolName == "agent_shutdown" || ToolName == "agent.shutdown") {
            IsError = true;
            ErrorMessage = "agent_shutdown is disallowed over remote MCP attach sessions";
        } else {
            nlohmann::json RpcResp;
            if (!RemoteClient->Call(ToolName, Arguments, RpcResp, ErrorMessage)) {
                IsError = true;
            } else if (RpcResp.contains("error") && RpcResp["error"].is_object()) {
                IsError = true;
                ErrorMessage = RpcResp["error"].value("message", std::string("Remote RPC error"));
            } else if (RpcResp.contains("result")) {
                ToolResult = RpcResp["result"];
            }
        }
    } else {
        IsError = true;
        ErrorMessage = "No active PlanaEngine dispatcher or remote IPC connection";
    }

    if (IsError) {
        const nlohmann::json ErrObj{{"error", ErrorMessage}};
        return MakeMcpResult(
            Id,
            nlohmann::json{
                {"isError", true},
                {"content",
                 nlohmann::json::array({
                     {{"type", "text"}, {"text", ErrObj.dump(2)}},
                 })},
                {"structuredContent", ErrObj},
            }
        );
    }

    nlohmann::json ContentBlocks = nlohmann::json::array();
    std::string Base64Png;
    if (ToolResult.is_object() && ToolResult.contains("png_base64") && ToolResult["png_base64"].is_string()) {
        Base64Png = ToolResult["png_base64"].get<std::string>();
    }

    ContentBlocks.push_back({
        {"type", "text"},
        {"text", ToolResult.dump(2)},
    });
    if (!Base64Png.empty()) {
        ContentBlocks.push_back({
            {"type", "image"},
            {"data", Base64Png},
            {"mimeType", "image/png"},
        });
    }

    const bool GoldenFailed = ToolResult.is_object() && ToolResult.contains("golden_diff") &&
        ToolResult["golden_diff"].is_object() && !ToolResult["golden_diff"].value("passed", true);

    return MakeMcpResult(
        Id,
        nlohmann::json{
            {"isError", GoldenFailed},
            {"content", std::move(ContentBlocks)},
            {"structuredContent", ToolResult},
        }
    );
}

}  // namespace plana::agent
