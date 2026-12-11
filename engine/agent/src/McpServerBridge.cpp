#include "plana/agent/McpServerBridge.h"

#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include "JsonRpcErrorCodes.h"
#include "plana/agent/AgentIpcClient.h"
#include "plana/agent/JsonRpcFraming.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"

namespace plana::agent {

namespace {

constexpr const char* DefaultMcpProtocolVersion = "2024-11-05";

// Sent once in the MCP initialize result so every agent places and orients entities with the same axes
// (AGENTS.md rule `axis-convention`).
constexpr const char* AgentConventionText =
    "PlanaEngine axis convention: right-handed, +Y up, units in meters. Every entity, cameras included, faces its "
    "local -Z axis; its right is local +X and its up is local +Y. To place something in front of, beside or above "
    "an entity, entity_local_to_world turns the offset into world values. Rotations are quaternions [w, x, y, z]; a "
    "yaw of +90 deg about +Y turns -Z toward -X (a left turn). look_at turns local -Z toward the target. Positions are "
    "WorldPosition64 [x, y, z] in meters. A "
    "SpotLight shines along its entity's local -Z (aim it with look_at); a PointLight lights every direction within "
    "range_m. Light units are physical (lux / lumens / nits): DirectionalLight.illuminance_lux (direct sun ~ "
    "100000, moonlight ~ 0.3), PointLight / SpotLight.intensity_lm (60 W bulb ~ 800, stage moving head ~ 30000; a "
    "spot's "
    "cone never changes its brightness), Environment.sky_luminance_nits. Overall image brightness is the active "
    "camera's Exposure.ev100 (sunny day ~ 14.5, indoor ~ 8, night stage ~ 5; higher = darker): keep lights at "
    "real-world values and change the exposure, not the lights, to brighten or darken a shot. The active camera is "
    "the Camera with is_active and the highest order; its lens is in Projection, Exposure and DepthOfField. "
    "Each tool description ends with its kind: [query] only reads; [edit] changes the world and scene_save keeps "
    "exactly the changed fields; [control] drives the running engine (stepping, timeline, tuning, files) and "
    "scene_save never keeps it. Save only when the user asks. scene_reload restarts the loaded scene from its "
    "file; engine_quit closes the engine. replay_save keeps the input since the scene started (use it when the "
    "user says something just looked wrong) and replay_play shows it again.";

core::Json MakeMcpResult(const core::Json& Id, core::Json Result) {
    return core::Json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"result", std::move(Result)},
    };
}

core::Json MakeMcpError(const core::Json& Id, i32 Code, std::string_view Message) {
    return core::Json{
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

        if (IsJsonRpcFramingHeader(Line)) {
            usize ContentLength = 0;
            usize ContentLengthCount = 0;

            // Every header line is checked: a frame without exactly one well-formed Content-Length is refused.
            const auto TryParseContentLengthLine = [&](std::string_view HeaderText) -> bool {
                const ContentLengthHeader Header = ParseContentLengthHeader(HeaderText, ContentLength);
                ContentLengthCount += (Header == ContentLengthHeader::Valid) ? 1u : 0u;
                return Header != ContentLengthHeader::Invalid;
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

            if (ContentLengthCount != 1) {
                return false;
            }

            OutPayload.resize(ContentLength);
            if (ContentLength > 0 && !Input.read(OutPayload.data(), static_cast<std::streamsize>(ContentLength))) {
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

McpServerBridge::McpServerBridge(AgentIpcClient& InRemoteClient, McpReconnect InReconnect)
    : RemoteClient(&InRemoteClient)
    , Reconnect(InReconnect)
    , ToolCatalog(AgentDispatcher::BuildDefaultToolCatalog()) {}

core::Json McpServerBridge::HandleMessage(const core::Json& Message) {
    if (!Message.IsObject()) {
        return MakeMcpError(nullptr, RpcInvalidRequest, "Invalid JSON-RPC message");
    }

    const bool HasId = Message.Contains("id");
    const core::Json IdValue = HasId ? Message["id"] : core::Json(nullptr);

    if (!Message.Contains("method") || !Message["method"].IsString()) {
        return HasId ? MakeMcpError(IdValue, RpcInvalidRequest, "Missing 'method' string") : core::Json{};
    }

    const auto& Method = *Message["method"].AsString();
    const core::Json Params =
        (Message.Contains("params") && Message["params"].IsObject()) ? Message["params"] : core::Json::MakeObject();

    // Standard MCP notifications do not emit responses.
    if (!HasId || Method.starts_with("notifications/")) {
        if (Method == "notifications/initialized") {
            InitializedHandshake = true;
        }
        return core::Json{};
    }

    if (Method == "initialize") {
        return HandleInitialize(IdValue, Params);
    }
    if (Method == "ping") {
        return MakeMcpResult(IdValue, core::Json::MakeObject());
    }
    if (Method == "tools/list") {
        return HandleToolsList(IdValue);
    }
    if (Method == "tools/call") {
        return HandleToolsCall(IdValue, Params);
    }

    // Convenience: also permit directPlana RPC method calls over the same channel.
    if (LocalDispatcher != nullptr) {
        return LocalDispatcher->ExecuteRequest(Message);
    }
    return MakeMcpError(IdValue, RpcMethodNotFound, std::format("Method '{}' not found", Method));
}

i32 McpServerBridge::RunStreamLoop(std::istream& Input, std::ostream& Output) {
    std::string RawPayload;
    bool UseContentLength = false;

    while (ReadNextMcpMessage(Input, RawPayload, UseContentLength)) {
        const std::optional<core::Json> Parsed = core::Json::Parse(RawPayload);
        core::Json Response;
        if (!Parsed) {
            Response = MakeMcpError(nullptr, RpcParseError, "JSON parse error");
        } else {
            Response = HandleMessage(*Parsed);
        }

        if (!Response.IsNull()) {
            const std::string Body = core::ToCompactJsonText(Response);
            if (UseContentLength) {
                Output << "Content-Length: " << Body.size() << "\r\n\r\n" << Body;
            } else {
                Output << Body << '\n';
            }
            Output.flush();
        }

        if (LocalDispatcher != nullptr && LocalDispatcher->IsQuitRequested()) {
            break;
        }
    }

    return 0;
}

core::Json McpServerBridge::HandleInitialize(const core::Json& Id, const core::Json& Params) {
    InitializedHandshake = true;
    std::string NegotiatedVersion = DefaultMcpProtocolVersion;
    if (Params.Contains("protocolVersion") && Params["protocolVersion"].IsString()) {
        NegotiatedVersion = *Params["protocolVersion"].AsString();
    }

    return MakeMcpResult(
        Id,
        core::Json{
            {"protocolVersion", NegotiatedVersion},
            {"capabilities",
             {
                 {"tools", {{"listChanged", false}}},
             }},
            {"serverInfo",
             {
                 {"name", "plana-engine"},
                 {"version", std::string(core::GetBuildInfo().Commit)},
             }},
            {"instructions", std::string(AgentConventionText)},
        }
    );
}

core::Json McpServerBridge::HandleToolsList(const core::Json& Id) const {
    core::Json ToolsArray = core::Json::MakeArray();
    for (const AgentToolSpecification& Specification : ToolCatalog) {
        ToolsArray.PushBack({
            {"name", std::string(Specification.Name)},
            {"description", Specification.Description},
            {"inputSchema", Specification.InputSchema},
            {"annotations",
             {
                 {"readOnlyHint", Specification.Kind == AgentToolKind::Query},
                 {"destructiveHint", Specification.Kind != AgentToolKind::Query},
             }},
        });
    }
    return MakeMcpResult(Id, core::Json{{"tools", std::move(ToolsArray)}});
}

core::Json McpServerBridge::HandleToolsCall(const core::Json& Id, const core::Json& Params) {
    if (!Params.Contains("name") || !Params["name"].IsString()) {
        return MakeMcpError(Id, RpcInvalidParams, "tools/call requires string parameter 'name'");
    }

    const auto& ToolName = *Params["name"].AsString();
    const core::Json Arguments = (Params.Contains("arguments") && Params["arguments"].IsObject())
        ? Params["arguments"]
        : core::Json::MakeObject();

    core::Json ToolResult;
    bool IsError = false;
    std::string ErrorMessage;

    if (LocalDispatcher != nullptr) {
        if (core::Result<core::Json> Called = LocalDispatcher->InvokeMethod(ToolName, Arguments); !Called) {
            IsError = true;
            ErrorMessage = std::move(Called).error().Message;
        } else {
            ToolResult = *std::move(Called);
        }
    } else if (
        RemoteClient != nullptr && Reconnect == McpReconnect::RunningEngine && !RemoteClient->IsConnected() &&
        !RemoteClient->ConnectToRunningEngine()
    ) {
        IsError = true;
        ErrorMessage = RemoteClient->GetLastError();
    } else if (RemoteClient != nullptr) {
        const core::Result<core::Json> Answer = RemoteClient->Call(ToolName, Arguments);
        const core::Json RpcResponse = Answer.has_value() ? *Answer : core::Json();
        if (!Answer) {
            IsError = true;
            ErrorMessage = Answer.error().Message;
        } else if (RpcResponse.Contains("error") && RpcResponse["error"].IsObject()) {
            IsError = true;
            ErrorMessage = RpcResponse["error"].StringOr("message", "Remote RPC error");
        } else if (RpcResponse.Contains("result")) {
            ToolResult = RpcResponse["result"];
        }
    } else {
        IsError = true;
        ErrorMessage = "No active PlanaEngine dispatcher or remote IPC connection";
    }

    if (IsError) {
        const core::Json ErrorObject{{"error", ErrorMessage}};
        return MakeMcpResult(
            Id,
            core::Json{
                {"isError", true},
                {"content",
                 core::Json::MakeArray({
                     {{"type", "text"}, {"text", core::ToCanonicalJsonText(ErrorObject)}},
                 })},
                {"structuredContent", ErrorObject},
            }
        );
    }

    core::Json ContentBlocks = core::Json::MakeArray();
    std::string Base64Png;
    if (ToolResult.IsObject() && ToolResult.Contains("png_base64") && ToolResult["png_base64"].IsString()) {
        Base64Png = *ToolResult["png_base64"].AsString();
    }

    ContentBlocks.PushBack({
        {"type", "text"},
        {"text", core::ToCanonicalJsonText(ToolResult)},
    });
    if (!Base64Png.empty()) {
        ContentBlocks.PushBack({
            {"type", "image"},
            {"data", Base64Png},
            {"mimeType", "image/png"},
        });
    }

    const bool GoldenFailed = ToolResult.IsObject() && ToolResult.Contains("golden_diff") &&
        ToolResult["golden_diff"].IsObject() && !ToolResult["golden_diff"]["passed"].AsBool().value_or(true);

    return MakeMcpResult(
        Id,
        core::Json{
            {"isError", GoldenFailed},
            {"content", std::move(ContentBlocks)},
            {"structuredContent", ToolResult},
        }
    );
}

}  // namespace plana::agent
