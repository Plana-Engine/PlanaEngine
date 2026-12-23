#include "plana/agent/McpServerBridge.h"

#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include "JsonRpcErrorCodes.h"
#include "plana/agent/JsonRpcFraming.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"

namespace plana::agent {

namespace {

constexpr const char* DefaultMcpProtocolVersion = "2024-11-05";

constexpr const char* AgentConventionText =
    "PlanaEngine axis convention: right-handed, +Y up, units in meters. Every entity, cameras included, faces its "
    "local -Z axis; its right is local +X and its up is local +Y. To place something in front of, beside or above "
    "an entity, entity_local_to_world turns the offset into world values. Rotations are degrees [pitch, yaw, roll] "
    "about x, y, z (right-hand rule, applied yaw, then pitch, then roll): yaw +90 turns -Z toward -X (a left turn), "
    "pitch +30 tilts -Z up. look_at turns local -Z toward the target. Positions are "
    "WorldPosition64 [x, y, z] in meters. A "
    "SpotLight shines along its entity's local -Z (aim it with look_at); a PointLight lights every direction within "
    "range_m, and a RectLight is a glowing rectangle of size_m that shines along local -Z, or both ways with "
    "two_sided. "
    "When a light comes out of a glowing mesh (bulb, sign), set its source_mesh to that entity: the mesh then glows by "
    "the light's lumens and does not block it. Light units are physical (lux / lumens / nits): "
    "DirectionalLight.illuminance_lux (direct sun ~ "
    "100000, moonlight ~ 0.3), PointLight / SpotLight / RectLight.intensity_lm (60 W bulb ~ 800, stage moving head ~ "
    "30000; a "
    "spot's "
    "cone never changes its brightness), Environment.sky_luminance_nits. Overall image brightness is the active "
    "camera's Exposure.ev100 (sunny day ~ 14.5, indoor ~ 8, night stage ~ 5; higher = darker): keep lights at "
    "real-world values and change the exposure, not the lights, to brighten or darken a shot. The active camera is "
    "the Camera with is_active and the highest order; its lens is in Projection, Exposure and DepthOfField. "
    "Each tool description ends with its kind: [query] only reads; [edit] changes the world and scene_save keeps "
    "exactly the changed fields; [control] drives the running engine (stepping, timeline, tuning, files) and "
    "scene_save never keeps it. Save only when the user asks. To make or polish a prefab, open it by itself with "
    "scene_load, look at it with render_turnaround before and after each change, and keep the file's part names. "
    "scene_reload restarts the loaded scene from its "
    "file; engine_quit closes the engine. replay_save keeps the input since the scene started (use it when the "
    "user says something just looked wrong) and replay_play shows it again.";

[[nodiscard]] core::Json ReadParams(const core::Json& Message, std::string_view Key) {
    return Message.Contains(Key) && !Message[Key].IsNull() ? Message[Key] : core::Json::MakeObject();
}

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

            const auto TryParseContentLengthLine = [&](std::string_view HeaderText) -> bool {
                const ContentLengthHeader Header = ParseContentLengthHeader(HeaderText, ContentLength);
                ContentLengthCount += (Header == ContentLengthHeader::Valid) ? 1u : 0u;
                return Header != ContentLengthHeader::Invalid;
            };

            if (!TryParseContentLengthLine(Line)) {
                return false;
            }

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

// The image block carries the picture, so the text beside it must not repeat it: some clients pass that text to the
// model.
[[nodiscard]] std::string TakeBase64Png(core::Json& ToolResult) {
    core::Json* Capture = &ToolResult;
    if (core::Json* const Observed = ToolResult.Find("observe")) {
        Capture = Observed->Find("capture");
    }
    core::Json* const Png = Capture != nullptr ? Capture->Find("png_base64") : nullptr;
    if (Png == nullptr || !Png->IsString()) {
        return {};
    }
    std::string Base64Png = *Png->AsString();
    Capture->Erase("png_base64");
    return Base64Png;
}

}  // namespace

McpServerBridge::McpServerBridge(AgentDispatcher& InDispatcher)
    : Dispatcher(InDispatcher) {
    core::Json Unseen;
    AddNewProblems(Unseen);
}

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
    const core::Json Params = ReadParams(Message, "params");
    if (!Params.IsObject()) {
        return HasId ? MakeMcpError(IdValue, RpcInvalidParams, "'params' must be a JSON object") : core::Json{};
    }

    if (!HasId || Method.starts_with("notifications/")) {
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

    return Dispatcher.ExecuteRequest(Message);
}

std::string McpServerBridge::HandleMessageText(std::string_view MessageText) {
    const std::optional<core::Json> Parsed = core::Json::Parse(MessageText);
    if (!Parsed.has_value()) {
        return Dispatcher.ExecuteRequestText(MessageText);
    }
    const std::string* Method =
        (Parsed->IsObject() && Parsed->Contains("method")) ? (*Parsed)["method"].AsString() : nullptr;
    const bool IsMcpMethod = Method != nullptr &&
        (*Method == "initialize" || *Method == "ping" || *Method == "tools/list" || *Method == "tools/call" ||
         Method->starts_with("notifications/"));
    if (!IsMcpMethod) {
        return Dispatcher.ExecuteRequestText(MessageText);
    }
    const core::Json Response = HandleMessage(*Parsed);
    return Response.IsNull() ? std::string{} : core::ToCompactJsonText(Response);
}

core::Json McpServerBridge::DescribeServer() const {
    return core::Json{
        {"instructions", std::string(AgentConventionText)},
        {"tools", BuildToolList()},
    };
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

        if (Dispatcher.GetCommands().IsQuitRequested()) {
            break;
        }
    }

    return 0;
}

core::Json McpServerBridge::HandleInitialize(const core::Json& Id, const core::Json& Params) const {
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
    return MakeMcpResult(Id, core::Json{{"tools", BuildToolList()}});
}

core::Json McpServerBridge::BuildToolList() const {
    core::Json ToolsArray = core::Json::MakeArray();
    for (const EditorCommand& Command : Dispatcher.GetCommands().ListCommands()) {
        ToolsArray.PushBack({
            {"name", std::string(Command.Name)},
            {"description", Command.Description},
            {"inputSchema", Command.InputSchema},
            {"annotations",
             {
                 {"readOnlyHint", Command.Kind == EditorCommandKind::Query},
                 {"destructiveHint", Command.Kind != EditorCommandKind::Query},
             }},
        });
    }
    return ToolsArray;
}

void McpServerBridge::AddNewProblems(core::Json& Answer) {
    core::Json Read = Dispatcher.GetCommands().ReadNewProblems(LogSequenceSeen);
    LogSequenceSeen = Read["last_sequence"].AsU64().value_or(LogSequenceSeen);
    if (Answer.IsObject() && !Read["lines"].IsEmpty()) {
        Answer["new_log_problems"] = core::Json{
            {"lines", std::move(Read["lines"])},
            {"omitted", std::move(Read["omitted"])},
        };
    }
}

core::Json McpServerBridge::HandleToolsCall(const core::Json& Id, const core::Json& Params) {
    if (!Params.Contains("name") || !Params["name"].IsString()) {
        return MakeMcpError(Id, RpcInvalidParams, "tools/call requires string parameter 'name'");
    }

    const auto& ToolName = *Params["name"].AsString();
    const core::Json Arguments = ReadParams(Params, "arguments");
    if (!Arguments.IsObject()) {
        return MakeMcpError(Id, RpcInvalidParams, "tools/call 'arguments' must be a JSON object");
    }

    core::Json ToolResult;
    bool IsError = false;
    std::string ErrorMessage;

    if (core::Result<core::Json> Called = Dispatcher.InvokeMethod(ToolName, Arguments); !Called) {
        IsError = true;
        ErrorMessage = std::move(Called).error().Message;
    } else {
        ToolResult = *std::move(Called);
    }

    if (IsError) {
        core::Json ErrorObject{{"error", ErrorMessage}};
        AddNewProblems(ErrorObject);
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

    AddNewProblems(ToolResult);
    core::Json ContentBlocks = core::Json::MakeArray();
    const std::string Base64Png = TakeBase64Png(ToolResult);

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

    return MakeMcpResult(
        Id,
        core::Json{
            {"isError", false},
            {"content", std::move(ContentBlocks)},
            {"structuredContent", ToolResult},
        }
    );
}

}  // namespace plana::agent
