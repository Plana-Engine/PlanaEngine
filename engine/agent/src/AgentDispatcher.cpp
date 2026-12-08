#include "plana/agent/AgentDispatcher.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "JsonRpcErrorCodes.h"
#include "JsonSchemaCheck.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/core/AsciiText.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Types.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/platform/FileWatcher.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

core::Json MakeErrorResponse(const core::Json& Id, i32 Code, std::string_view Message) {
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

core::Json MakeSuccessResponse(const core::Json& Id, core::Json Result) {
    return core::Json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"result", std::move(Result)},
    };
}

// Tells the undo journal what an entity_patch is about to change (after validation, before any mutation).
void RecordPatchForUndo(
    AgentUndoJournal& Journal,
    const world::World& SourceWorld,
    world::EntityId Target,
    bool ChangesNameOrTag,
    const core::Json* ComponentPatch,
    const std::vector<std::string>& RemoveNames,
    bool HasLookAt
) {
    if (ChangesNameOrTag) {
        Journal.BeforeNameAndTag(SourceWorld, Target);
    }
    if (ComponentPatch != nullptr) {
        for (const auto& [ComponentName, ComponentPayload] : ComponentPatch->Members()) {
            std::vector<std::string> Fields;
            if (ComponentPayload.IsObject()) {
                for (const auto& [FieldKey, FieldValue] : ComponentPayload.Members()) {
                    (void)FieldValue;
                    Fields.push_back(FieldKey);
                }
            }
            Journal.BeforeComponentFields(SourceWorld, Target, ComponentName, Fields);
        }
    }
    for (const std::string& ComponentName : RemoveNames) {
        Journal.BeforeComponentRemoved(SourceWorld, Target, ComponentName);
    }
    if (HasLookAt) {
        const std::array<std::string, 1> RotationField = {"rotation"};
        Journal.BeforeComponentFields(SourceWorld, Target, "Transform", RotationField);
    }
}

std::string EncodeBase64(const std::vector<u8>& Bytes) {
    static constexpr std::string_view Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string Out;
    Out.reserve(((Bytes.size() + 2ULL) / 3ULL) * 4ULL);

    usize Index = 0;
    while (Index + 3 <= Bytes.size()) {
        const u32 Triple = (static_cast<u32>(Bytes[Index]) << 16u) | (static_cast<u32>(Bytes[Index + 1]) << 8u) |
            static_cast<u32>(Bytes[Index + 2]);
        Out.push_back(Alphabet[(Triple >> 18u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 12u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 6u) & 0x3Fu]);
        Out.push_back(Alphabet[Triple & 0x3Fu]);
        Index += 3;
    }

    const usize Remaining = Bytes.size() - Index;
    if (Remaining == 1) {
        const u32 Triple = static_cast<u32>(Bytes[Index]) << 16u;
        Out.push_back(Alphabet[(Triple >> 18u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 12u) & 0x3Fu]);
        Out.push_back('=');
        Out.push_back('=');
    } else if (Remaining == 2) {
        const u32 Triple = (static_cast<u32>(Bytes[Index]) << 16u) | (static_cast<u32>(Bytes[Index + 1]) << 8u);
        Out.push_back(Alphabet[(Triple >> 18u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 12u) & 0x3Fu]);
        Out.push_back(Alphabet[(Triple >> 6u) & 0x3Fu]);
        Out.push_back('=');
    }
    return Out;
}

bool ReadOptionalString(
    const core::Json& Object,
    std::string_view Key,
    std::string_view Default,
    std::string& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue.assign(Default);
        return true;
    }
    if (!It->IsString()) {
        OutError = std::format("'{}' must be a string", Key);
        return false;
    }
    OutValue = *It->AsString();
    return true;
}

bool ReadOptionalBool(
    const core::Json& Object,
    std::string_view Key,
    bool Default,
    bool& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (!It->IsBool()) {
        OutError = std::format("'{}' must be a boolean", Key);
        return false;
    }
    OutValue = It->AsBool().value_or(false);
    return true;
}

bool ReadOptionalU64(
    const core::Json& Object,
    std::string_view Key,
    u64 Default,
    u64& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (const std::optional<u64> Value = It->AsU64()) {
        OutValue = *Value;
        return true;
    }
    OutError = std::format("'{}' must be a non-negative integer", Key);
    return false;
}

bool ReadOptionalU32(
    const core::Json& Object,
    std::string_view Key,
    u32 Default,
    u32& OutValue,
    std::string& OutError
) {
    u64 Raw = Default;
    if (!ReadOptionalU64(Object, Key, Default, Raw, OutError)) {
        return false;
    }
    if (Raw > static_cast<u64>(std::numeric_limits<u32>::max())) {
        OutError = std::format("'{}' exceeds 32-bit unsigned range", Key);
        return false;
    }
    OutValue = static_cast<u32>(Raw);
    return true;
}

bool ReadOptionalF32(
    const core::Json& Object,
    std::string_view Key,
    f32 Default,
    f32& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (!It->IsNumber()) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    const f32 Candidate = It->AsF32().value_or(0.0f);
    if (!std::isfinite(Candidate)) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    OutValue = Candidate;
    return true;
}

bool ReadOptionalF64(
    const core::Json& Object,
    std::string_view Key,
    f64 Default,
    f64& OutValue,
    std::string& OutError
) {
    const auto It = Object.Find(Key);
    if (It == nullptr || It->IsNull()) {
        OutValue = Default;
        return true;
    }
    if (!It->IsNumber()) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    const f64 Candidate = It->AsF64().value_or(0.0);
    if (!std::isfinite(Candidate)) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    OutValue = Candidate;
    return true;
}

// Refuses a parent the hierarchy cannot hold: a ChildOf parent that is not alive, closes a cycle or nests deeper than
// SyncTransforms resolves (World::ValidateParent), a parent on an entity with a root-only component (physics body,
// socket, camera rig: their systems write world values into Transform), and look_at on a child (look_at aims in world
// space; a child's rotation is relative to its parent). Entity is invalid for a spawn (nothing exists yet).
bool ValidateTransformParenting(
    const world::World& TargetWorld,
    world::EntityId Entity,
    const core::Json* ComponentsJson,
    bool HasLookAt,
    std::string& OutError
) {
    const core::Json* ChildOfJson = nullptr;
    if (ComponentsJson != nullptr && ComponentsJson->IsObject() && ComponentsJson->Contains("ChildOf") &&
        (*ComponentsJson)["ChildOf"].IsObject()) {
        ChildOfJson = &(*ComponentsJson)["ChildOf"];
    }
    core::Uuid ParentId{};
    if (ChildOfJson != nullptr && ChildOfJson->Contains("parent")) {
        std::string ParseError;
        if (!core::FieldCodec<core::Uuid>::FromJson((*ChildOfJson)["parent"], ParentId, ParseError)) {
            return true;  // The component validation reports the malformed value.
        }
    } else if (const auto* Current = TargetWorld.TryGet<world::ChildOfComponent>(Entity)) {
        ParentId = Current->Parent.Id;
    }
    if (!ParentId.IsValid()) {
        return true;
    }

    if (HasLookAt) {
        OutError =
            "look_at cannot aim an entity with a ChildOf parent (its rotation is relative to the parent); set "
            "Transform.rotation in the parent's space instead";
        return false;
    }

    std::string RootOnly = Entity.IsValid() ? TargetWorld.FindRootOnlyComponent(Entity) : std::string{};
    if (RootOnly.empty() && ComponentsJson != nullptr && ComponentsJson->IsObject()) {
        for (const auto& [ComponentName, Payload] : ComponentsJson->Members()) {
            const world::IComponentPool* Pool = TargetWorld.FindPoolByName(ComponentName);
            if (Pool != nullptr && Pool->GetTypeDescriptor().RootOnly) {
                RootOnly = ComponentName;
                break;
            }
        }
    }
    if (!RootOnly.empty()) {
        OutError = std::format(
            "ChildOf is not allowed with the {} component: it only works on an entity without a parent",
            RootOnly
        );
        return false;
    }
    return TargetWorld.ValidateParent(Entity, ParentId, OutError);
}

bool ResolveTargetEntity(
    world::World& TargetWorld,
    const core::Json& Params,
    world::EntityId& OutEntity,
    std::string& OutError
) {
    if (Params.Contains("uuid") && !Params["uuid"].IsNull()) {
        if (!Params["uuid"].IsString()) {
            OutError = "'uuid' must be a string";
            return false;
        }
        core::Uuid ParsedUuid{};
        if (!core::Uuid::TryParse(*Params["uuid"].AsString(), ParsedUuid)) {
            OutError = "invalid 'uuid' format";
            return false;
        }
        OutEntity = TargetWorld.FindEntityByUuid(ParsedUuid);
        if (!OutEntity.IsValid()) {
            OutError = std::format("no alive entity found for uuid '{}'", *Params["uuid"].AsString());
            return false;
        }
        return true;
    }

    if (Params.Contains("name") && !Params["name"].IsNull()) {
        if (!Params["name"].IsString()) {
            OutError = "'name' must be a string";
            return false;
        }
        const auto& TargetName = *Params["name"].AsString();
        OutEntity = TargetWorld.FindEntityByName(TargetName);
        if (!OutEntity.IsValid()) {
            OutError = std::format("no alive entity found with name '{}'", TargetName);
            return false;
        }
        // Names are not unique: refuse to guess between several entities with the same name.
        std::vector<std::string> SameName;
        TargetWorld.Each<world::NameComponent>([&](world::EntityId Entity, const world::NameComponent& Name) {
            if (Name.Name == TargetName) {
                SameName.push_back(TargetWorld.GetUuid(Entity).ToString());
            }
        });
        if (SameName.size() > 1u) {
            std::string UuidList;
            for (const std::string& Id : SameName) {
                UuidList += UuidList.empty() ? Id : ", " + Id;
            }
            OutError = std::format(
                "{} entities are named '{}'; address one by 'uuid': {}",
                SameName.size(),
                TargetName,
                UuidList
            );
            return false;
        }
        return true;
    }

    OutError = "must specify target entity via 'uuid' or a unique 'name'";
    return false;
}

// Agent RPC file paths are untrusted: only logical paths inside a VFS mount resolve, never absolute,
// drive, UNC or CWD-relative physical paths (VirtualFileSystem::ResolveMounted*Path).
std::string ResolveAgentReadPath(const runtime::Runtime& Engine, std::string_view LogicalPath, std::string& OutError) {
    std::string Physical = Engine.GetVfs().ResolveMountedReadPath(LogicalPath);
    if (Physical.empty()) {
        OutError = std::format(
            "'{}' is not an existing file inside a VFS mount; pass a logical path such as "
            "'engine://scenes/<name>.scene.json' or 'game://scenes/<name>.scene.json' (absolute and '..' paths "
            "are rejected)",
            LogicalPath
        );
    }
    return Physical;
}

std::string ResolveAgentWritePath(const runtime::Runtime& Engine, std::string_view LogicalPath, std::string& OutError) {
    std::string Physical = Engine.GetVfs().ResolveMountedWritePath(LogicalPath);
    if (Physical.empty()) {
        OutError = std::format(
            "'{}' is not inside a writable VFS mount; pass a logical path such as 'captures/<name>.png' or "
            "'game://scenes/<name>.scene.json' (absolute and '..' paths are rejected)",
            LogicalPath
        );
    }
    return Physical;
}

// render_capture `visualization_mode`: switches the "render" Tuning mode for one capture and puts the previous mode
// back when the capture is done (also on failure), so the capture is live-only like the rest of render_capture.
class ScopedVisualizationMode final {
public:
    explicit ScopedVisualizationMode(runtime::RenderTuningStore& InTuning)
        : Tuning(InTuning) {}
    ScopedVisualizationMode(const ScopedVisualizationMode&) = delete;
    ScopedVisualizationMode& operator=(const ScopedVisualizationMode&) = delete;
    ~ScopedVisualizationMode() {
        if (Active && Tuning.GetParams().VisualizationMode != Previous) {
            Tuning.EditParams([this](runtime::RenderTuningParams& Params) {
                Params.VisualizationMode = Previous;
            });
        }
    }

    // Applies Params["visualization_mode"] when present; false (with OutError naming the modes) for an unknown one.
    [[nodiscard]] bool Apply(const core::Json& Params, std::string& OutError) {
        if (!Params.Contains("visualization_mode")) {
            return true;
        }
        const render::VisualizationMode Before = Tuning.GetParams().VisualizationMode;
        std::string PatchError;
        if (!Tuning.PatchFromJson(core::Json{{"visualization_mode", Params["visualization_mode"]}}, PatchError)) {
            OutError = std::format("visualization_mode: {} (modes: {})", PatchError, ListModeNames());
            return false;
        }
        Previous = Before;
        Active = true;
        return true;
    }

private:
    static std::string ListModeNames() {
        std::string Names;
        if (const core::FieldDescriptor* Field =
                runtime::RenderTuningParams::DescribeType().FindField("visualization_mode")) {
            for (const core::EnumEntry& Option : Field->EnumOptions) {
                Names += Names.empty() ? Option.Name : ", " + Option.Name;
            }
        }
        return Names;
    }

    runtime::RenderTuningStore& Tuning;
    render::VisualizationMode Previous = render::VisualizationMode::Lit;
    bool Active = false;
};

}  // namespace

AgentDispatcher::AgentDispatcher(runtime::Runtime& InRuntime) noexcept
    : TargetRuntime(InRuntime) {}

core::Json AgentDispatcher::ExecuteRequest(const core::Json& Request) {
    if (!Request.IsObject()) {
        ++ErrorsReturned;
        return MakeErrorResponse(nullptr, RpcInvalidRequest, "Request must be a JSON object");
    }

    const bool HasId = Request.Contains("id");
    const core::Json IdValue = HasId ? Request["id"] : core::Json(nullptr);

    if (!Request.Contains("method") || !Request["method"].IsString()) {
        ++ErrorsReturned;
        return MakeErrorResponse(IdValue, RpcInvalidRequest, "Missing or non-string 'method' field");
    }

    core::Json Params = core::Json::MakeObject();
    if (Request.Contains("params") && !Request["params"].IsNull()) {
        if (!Request["params"].IsObject()) {
            ++ErrorsReturned;
            return MakeErrorResponse(IdValue, RpcInvalidParams, "'params' must be a JSON object");
        }
        Params = Request["params"];
    }

    ++RequestsHandled;
    core::Json Result;
    i32 ErrorCode = 0;
    std::string ErrorMessage;
    bool Ok = false;
    try {
        Ok = InvokeMethod(*Request["method"].AsString(), Params, Result, ErrorCode, ErrorMessage);
    } catch (const nlohmann::json::exception& Ex) {
        Ok = false;
        ErrorCode = RpcInvalidParams;
        ErrorMessage = std::format("invalid JSON parameter type: {}", Ex.what());
    } catch (const std::exception& Ex) {
        Ok = false;
        ErrorCode = RpcExecutionError;
        ErrorMessage = std::format("internal dispatch exception: {}", Ex.what());
    }

    if (!HasId) {
        return core::Json{};
    }

    if (!Ok) {
        ++ErrorsReturned;
        return MakeErrorResponse(IdValue, ErrorCode, ErrorMessage);
    }
    return MakeSuccessResponse(IdValue, std::move(Result));
}

std::string AgentDispatcher::ExecuteRequestText(std::string_view RawJsonText) {
    std::optional<core::Json> ParsedText = core::Json::Parse(RawJsonText);
    if (!ParsedText.has_value()) {
        ++ErrorsReturned;
        return core::ToCompactJsonText(MakeErrorResponse(nullptr, RpcParseError, "Invalid JSON payload"));
    }
    const core::Json& Parsed = *ParsedText;

    if (Parsed.IsArray()) {
        if (Parsed.IsEmpty()) {
            ++ErrorsReturned;
            return core::ToCompactJsonText(MakeErrorResponse(nullptr, RpcInvalidRequest, "Empty JSON-RPC batch"));
        }
        core::Json BatchOut = core::Json::MakeArray();
        for (const core::Json& Item : Parsed.Elements()) {
            core::Json Response = ExecuteRequest(Item);
            if (!Response.IsNull()) {
                BatchOut.PushBack(std::move(Response));
            }
        }
        return BatchOut.IsEmpty() ? std::string{} : core::ToCompactJsonText(BatchOut);
    }

    const core::Json Response = ExecuteRequest(Parsed);
    return Response.IsNull() ? std::string{} : core::ToCompactJsonText(Response);
}

bool AgentDispatcher::InvokeMethod(
    std::string_view Method,
    const core::Json& Params,
    core::Json& OutResult,
    i32& OutErrorCode,
    std::string& OutErrorMessage
) {
    OutErrorCode = RpcInvalidParams;
    // Every handler reads Params as an object; ExecuteRequest and the MCP bridge pass {} when params are absent.
    if (!Params.IsObject()) {
        OutErrorMessage = std::format("{} params must be a JSON object", Method);
        return false;
    }
    const AgentToolSpecification* Tool = FindTool(Method);
    if (Tool == nullptr) {
        OutErrorCode = RpcMethodNotFound;
        OutErrorMessage = std::format("Unknown tool '{}'", Method);
        if (Method.find('.') != std::string_view::npos) {
            OutErrorMessage += "; tool names use '_', never '.' (tools/list has them all)";
        }
        return false;
    }
    if (!CheckJsonAgainstSchema(Params, Tool->InputSchema, "params", OutErrorMessage)) {
        OutErrorMessage = std::format("{}: {}", Method, OutErrorMessage);
        return false;
    }

    if (Method == "world_query") {
        return HandleWorldQuery(Params, OutResult, OutErrorMessage);
    }
    if (Method == "subsystem_inspect") {
        return HandleSubsystemInspect(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_inspect") {
        return HandleEntityInspect(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_spawn") {
        return HandleEntitySpawn(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_despawn") {
        return HandleEntityDespawn(Params, OutResult, OutErrorMessage);
    }
    if (Method == "prefab_spawn") {
        return HandlePrefabSpawn(Params, OutResult, OutErrorMessage);
    }
    if (Method == "prefab_create") {
        return HandlePrefabCreate(Params, OutResult, OutErrorMessage);
    }
    if (Method == "prefab_thumbnail") {
        return HandlePrefabThumbnail(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_patch") {
        return HandleEntityPatch(Params, OutResult, OutErrorMessage);
    }
    if (Method == "sim_step") {
        return HandleSimStep(Params, OutResult, OutErrorMessage);
    }
    if (Method == "world_send_request") {
        return HandleWorldSendRequest(Params, OutResult, OutErrorMessage);
    }
    if (Method == "sim_set_speed") {
        return HandleSimSetSpeed(Params, OutResult, OutErrorMessage);
    }
    if (Method == "log_read") {
        return HandleLogRead(Params, OutResult, OutErrorMessage);
    }
    if (Method == "log_set_level") {
        return HandleLogSetLevel(Params, OutResult, OutErrorMessage);
    }
    if (Method == "render_capture") {
        const bool Ok = HandleRenderCapture(Params, OutResult, OutErrorMessage);
        if (!Ok) {
            OutErrorCode = RpcExecutionError;
        }
        return Ok;
    }
    if (Method == "capture_read") {
        return HandleCaptureRead(Params, OutResult, OutErrorMessage);
    }
    if (Method == "capture_restore") {
        const bool Ok = HandleCaptureRestore(Params, OutResult, OutErrorMessage);
        if (Ok && UndoJournal != nullptr && OutResult["scene_loaded"].AsBool().value_or(false)) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Method == "perf_inspect") {
        return HandlePerformanceSnapshot(Params, OutResult, OutErrorMessage);
    }
    if (Method == "scene_load" || Method == "scene_reload" || Method == "scene_clear") {
        const bool Ok = (Method == "scene_load") ? HandleSceneLoad(Params, OutResult, OutErrorMessage)
            : (Method == "scene_reload")         ? HandleSceneReload(Params, OutResult, OutErrorMessage)
                                                 : HandleSceneClear(Params, OutResult, OutErrorMessage);
        if (Ok && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Method == "scene_save") {
        return HandleSceneSave(Params, OutResult, OutErrorMessage);
    }
    if (Method == "replay_save" || Method == "replay_play" || Method == "replay_inspect" || Method == "replay_stop") {
        const bool Ok = HandleReplay(Method.substr(7), Params, OutResult, OutErrorMessage);
        if (Ok && Method == "replay_play" && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Method == "tuning_inspect") {
        return HandleTuningGet(Params, OutResult, OutErrorMessage);
    }
    if (Method == "tuning_patch") {
        return HandleTuningPatch(Params, OutResult, OutErrorMessage);
    }
    if (Method == "debug_draw") {
        return HandleDebugDraw(Params, OutResult, OutErrorMessage);
    }
    if (Method == "material_inspect" || Method == "material_patch" || Method == "material_reset") {
        return HandleMaterial(Method.substr(9), Params, OutResult, OutErrorMessage);
    }
    if (Method == "timeline_play" || Method == "timeline_pause" || Method == "timeline_seek" ||
        Method == "timeline_inspect") {
        return HandleTimeline(Method.substr(9), Params, OutResult, OutErrorMessage);
    }
    if (Method == "engine_quit") {
        QuitRequested = true;
        TargetRuntime.GetPlatform().RequestQuit();
        PLANA_LOG_INFO(Agent, "Received engine_quit request");
        OutResult = core::Json{{"quitting", true}};
        return true;
    }

    if (Method == "engine_rebuild_restart") {
        if (!TargetRuntime.IsRebuildRestartAvailable()) {
            OutErrorCode = RpcExecutionError;
            OutErrorMessage =
                "engine_rebuild_restart works only from the DevTools AI chat; ask the user to rebuild "
                "and restart the engine";
            return false;
        }
        TargetRuntime.RequestRebuildRestart();
        PLANA_LOG_INFO(Agent, "Received engine_rebuild_restart request");
        OutResult = core::Json{
            {"restart_scheduled", true},
            {"next",
             "End your reply now. When it ends the engine quits, rebuilds, starts again in the same scene and "
             "sends you a message with the build result."},
        };
        return true;
    }

    OutErrorCode = RpcMethodNotFound;
    OutErrorMessage = std::format("Unknown tool '{}'", Method);
    return false;
}

bool AgentDispatcher::HandleWorldQuery(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    const world::World& WorldRef = TargetRuntime.GetWorld();

    std::vector<std::string> WithComponents;
    std::vector<std::string> WithoutComponents;
    if (Params.Contains("with_components")) {
        if (!Params["with_components"].IsArray()) {
            OutError = "'with_components' must be an array of component names";
            return false;
        }
        for (const auto& Entry : Params["with_components"].Elements()) {
            if (!Entry.IsString()) {
                OutError = "'with_components' entries must be strings";
                return false;
            }
            WithComponents.push_back(*Entry.AsString());
        }
    }
    if (Params.Contains("without_components")) {
        if (!Params["without_components"].IsArray()) {
            OutError = "'without_components' must be an array of component names";
            return false;
        }
        for (const auto& Entry : Params["without_components"].Elements()) {
            if (!Entry.IsString()) {
                OutError = "'without_components' entries must be strings";
                return false;
            }
            WithoutComponents.push_back(*Entry.AsString());
        }
    }

    std::string ExactName;
    std::string NameContains;
    std::string ExactTag;
    std::string UuidFilter;
    bool IncludeComponents = true;
    bool IncludeSchemas = false;
    u64 Limit64 = 10000;
    u64 Offset64 = 0;
    if (!ReadOptionalString(Params, "name", {}, ExactName, OutError) ||
        !ReadOptionalString(Params, "name_contains", {}, NameContains, OutError) ||
        !ReadOptionalString(Params, "tag", {}, ExactTag, OutError) ||
        !ReadOptionalString(Params, "uuid", {}, UuidFilter, OutError) ||
        !ReadOptionalBool(Params, "include_components", true, IncludeComponents, OutError) ||
        !ReadOptionalBool(Params, "include_schemas", false, IncludeSchemas, OutError) ||
        !ReadOptionalU64(Params, "limit", 10000, Limit64, OutError) ||
        !ReadOptionalU64(Params, "offset", 0, Offset64, OutError)) {
        return false;
    }
    const auto Limit = static_cast<usize>(Limit64);
    const auto Offset = static_cast<usize>(Offset64);

    const std::vector<world::EntityId> AllAlive = WorldRef.GetAliveEntitiesSorted();
    core::Json MatchedEntities = core::Json::MakeArray();
    usize MatchIndex = 0;

    for (const world::EntityId Entity : AllAlive) {
        if (!UuidFilter.empty() && WorldRef.GetUuid(Entity).ToString() != UuidFilter) {
            continue;
        }

        const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(Entity);
        const std::string EntityName = NameEntry != nullptr ? NameEntry->Name : std::string{};
        const std::string EntityTag = NameEntry != nullptr ? NameEntry->Tag : std::string{};

        if (!ExactName.empty() && EntityName != ExactName) {
            continue;
        }
        if (!NameContains.empty() && EntityName.find(NameContains) == std::string::npos) {
            continue;
        }
        if (!ExactTag.empty() && EntityTag != ExactTag) {
            continue;
        }

        bool HasRequired = true;
        for (const std::string& RequestName : WithComponents) {
            const world::IComponentPool* Pool = WorldRef.FindPoolByName(RequestName);
            if (Pool == nullptr || !Pool->Contains(Entity)) {
                HasRequired = false;
                break;
            }
        }
        if (!HasRequired) {
            continue;
        }

        bool HasExcluded = false;
        for (const std::string& ExcludedName : WithoutComponents) {
            const world::IComponentPool* Pool = WorldRef.FindPoolByName(ExcludedName);
            if (Pool != nullptr && Pool->Contains(Entity)) {
                HasExcluded = true;
                break;
            }
        }
        if (HasExcluded) {
            continue;
        }

        if (MatchIndex >= Offset && MatchedEntities.Size() < Limit) {
            if (IncludeComponents) {
                MatchedEntities.PushBack(WorldRef.SerializeEntity(Entity, core::FieldFlags::Inspectable));
            } else {
                MatchedEntities.PushBack({
                    {"uuid", WorldRef.GetUuid(Entity).ToString()},
                    {"name", EntityName},
                    {"tag", EntityTag},
                });
            }
        }
        ++MatchIndex;
    }

    OutResult = core::Json{
        {"scene_name", WorldRef.GetSceneName()},
        {"total_alive", AllAlive.size()},
        {"matched_count", MatchIndex},
        {"entities", std::move(MatchedEntities)},
    };

    if (IncludeSchemas) {
        core::Json Schemas = core::Json::MakeObject();
        for (const core::TypeDescriptor* Description : WorldRef.GetRegisteredComponents()) {
            Schemas[Description->Name] = Description->BuildJsonSchema();
        }
        OutResult["component_schemas"] = std::move(Schemas);
        core::Json RequestSchemas = core::Json::MakeObject();
        for (const core::TypeDescriptor* Description : WorldRef.GetRequestTypes()) {
            RequestSchemas[Description->Name] = Description->BuildJsonSchema();
        }
        OutResult["request_schemas"] = std::move(RequestSchemas);
    }

    return true;
}

bool AgentDispatcher::HandleSubsystemInspect(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string Target = "all";
    if (Params.Contains("subsystem") && !Params["subsystem"].IsNull()) {
        if (!ReadOptionalString(Params, "subsystem", "all", Target, OutError)) {
            return false;
        }
    }

    if (Target == "all") {
        OutResult = TargetRuntime.Inspect();
        OutResult["agent_dispatcher"] = Inspect();
        return true;
    }
    if (Target == "agent") {
        OutResult = Inspect();
        return true;
    }
    if (TargetRuntime.InspectSubsystem(Target, OutResult)) {
        return true;
    }

    OutError = std::format("unknown subsystem '{}'", Target);
    return false;
}

bool AgentDispatcher::HandleEntityInspect(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    world::EntityId TargetEntity{};
    if (!ResolveTargetEntity(WorldRef, Params, TargetEntity, OutError)) {
        return false;
    }
    const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(TargetEntity);
    OutResult = core::Json{
        {"uuid", WorldRef.GetUuid(TargetEntity).ToString()},
        {"name", (NameEntry != nullptr) ? NameEntry->Name : std::string{}},
        {"world", WorldRef.SerializeEntity(TargetEntity, core::FieldFlags::Inspectable)},
    };
    const core::Json EngineState = TargetRuntime.InspectEntityEngineState(TargetEntity);
    for (const auto& [Key, Value] : EngineState.Members()) {
        OutResult[Key] = Value;
    }
    return true;
}

bool AgentDispatcher::HandleEntitySpawn(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    world::World& WorldRef = TargetRuntime.GetWorld();

    core::Uuid ExplicitUuid{};
    if (Params.Contains("uuid") && !Params["uuid"].IsNull()) {
        if (!Params["uuid"].IsString() || !core::Uuid::TryParse(*Params["uuid"].AsString(), ExplicitUuid) ||
            !ExplicitUuid.IsValid()) {
            OutError = "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)";
            return false;
        }
    }

    std::string Name;
    std::string Tag;
    if (!ReadOptionalString(Params, "name", {}, Name, OutError) ||
        !ReadOptionalString(Params, "tag", {}, Tag, OutError)) {
        return false;
    }

    // spawn only creates: changing an existing entity is entity_patch, which records just the changed fields.
    if (ExplicitUuid.IsValid() && WorldRef.FindEntityByUuid(ExplicitUuid).IsValid()) {
        OutError = std::format(
            "an entity with uuid {} already exists; use entity_patch to change it",
            ExplicitUuid.ToString()
        );
        return false;
    }

    // Phase 1: Validate components and look_at BEFORE creating or mutating any entity.
    if (Params.Contains("components") && !Params["components"].IsNull()) {
        if (!WorldRef.ValidateEntityComponentsJson(
                world::EntityId{},
                Params["components"],
                OutError,
                core::FieldFlags::LiveTunable
            )) {
            return false;
        }
    }

    bool HasLookAt = false;
    core::WorldPosition64 TargetPosition{};
    if (Params.Contains("look_at") && !Params["look_at"].IsNull()) {
        std::string CoordinateError;
        if (!core::FieldCodec<core::WorldPosition64>::FromJson(Params["look_at"], TargetPosition, CoordinateError)) {
            OutError = std::format("look_at: {}", CoordinateError);
            return false;
        }
        HasLookAt = true;
    }

    const core::Json* SpawnComponents =
        (Params.Contains("components") && !Params["components"].IsNull()) ? &Params["components"] : nullptr;
    if (!ValidateTransformParenting(WorldRef, world::EntityId{}, SpawnComponents, HasLookAt, OutError)) {
        return false;
    }
    OutError = WorldRef.FindMissingRequiredComponents(
        world::EntityId{},
        SpawnComponents != nullptr ? core::Json(*SpawnComponents) : core::Json{}
    );
    if (!OutError.empty()) {
        return false;
    }

    // Phase 2: Commit validated entity creation and component state. An entity made by editing gets a random Uuid
    // (not the game's seeded sequence), so scenes edited in different sessions never share Uuids.
    const core::Uuid SpawnUuid = ExplicitUuid.IsValid() ? ExplicitUuid : core::Uuid::NewRandom();
    const world::EntityId Created = WorldRef.SpawnWithUuid(Name, SpawnUuid);
    if (!Created.IsValid()) {
        OutError =
            std::format("an entity with uuid {} already exists; use entity_patch to change it", SpawnUuid.ToString());
        return false;
    }

    if (!Name.empty() || !Tag.empty()) {
        auto& NameEntry = WorldRef.AddOrReplace<world::NameComponent>(Created);
        NameEntry.Name = Name;
        NameEntry.Tag = Tag;
    }

    if (Params.Contains("components") && !Params["components"].IsNull()) {
        if (!WorldRef
                 .ApplyEntityComponentsJson(Created, Params["components"], OutError, core::FieldFlags::LiveTunable)) {
            return false;
        }
    }

    if (HasLookAt) {
        auto& Transform = WorldRef.GetOrAdd<world::TransformComponent>(Created);
        Transform.SetLookAt(TargetPosition);
    }

    WorldRef.SyncTransforms();
    TargetRuntime.GetSceneEdits().RecordSpawn(WorldRef, Created);
    if (UndoJournal != nullptr) {
        UndoJournal->AfterEntitySpawned(WorldRef, Created);
    }
    PLANA_LOG_INFO(
        Agent,
        "Spawned entity '{}' (uuid={}, alive={})",
        Name.empty() ? "<unnamed>" : Name,
        WorldRef.GetUuid(Created).ToString(),
        WorldRef.GetAliveEntityCount()
    );
    OutResult = WorldRef.SerializeEntity(Created, core::FieldFlags::Inspectable);
    return true;
}

bool AgentDispatcher::HandleEntityDespawn(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    world::EntityId Target{};
    if (!ResolveTargetEntity(WorldRef, Params, Target, OutError)) {
        return false;
    }
    const std::string DespawnedUuid = WorldRef.GetUuid(Target).ToString();
    // Children go with their parent (World::Despawn), so each one is journaled and saved as despawned too.
    core::Json DespawnedUuids = core::Json::MakeArray();
    for (const world::EntityId Member : WorldRef.CollectWithDescendants(Target)) {
        if (UndoJournal != nullptr) {
            UndoJournal->BeforeEntityDestroyed(WorldRef, Member);
        }
        TargetRuntime.GetSceneEdits().RecordDestroyed(WorldRef.GetUuid(Member));
        DespawnedUuids.PushBack(WorldRef.GetUuid(Member).ToString());
    }
    (void)WorldRef.Despawn(Target);
    OutResult = core::Json{
        {"uuid", DespawnedUuid},
        {"despawned_uuids", std::move(DespawnedUuids)},
    };
    return true;
}

bool AgentDispatcher::HandleEntityPatch(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    world::EntityId Target{};
    if (!ResolveTargetEntity(WorldRef, Params, Target, OutError)) {
        return false;
    }

    // Phase 1: Validate all patch fields BEFORE mutating Target (transactional patch).
    const bool HasSetName = Params.Contains("set_name") && !Params["set_name"].IsNull();
    const bool HasSetTag = Params.Contains("set_tag") && !Params["set_tag"].IsNull();
    std::string NewName;
    std::string NewTag;
    if (HasSetName && !ReadOptionalString(Params, "set_name", {}, NewName, OutError)) {
        return false;
    }
    if (HasSetTag && !ReadOptionalString(Params, "set_tag", {}, NewTag, OutError)) {
        return false;
    }

    const core::Json* ComponentPatch = nullptr;
    if (Params.Contains("components") && !Params["components"].IsNull()) {
        ComponentPatch = &Params["components"];
    } else if (Params.Contains("set_components") && !Params["set_components"].IsNull()) {
        ComponentPatch = &Params["set_components"];
    }
    if (ComponentPatch != nullptr &&
        !WorldRef.ValidateEntityComponentsJson(Target, *ComponentPatch, OutError, core::FieldFlags::LiveTunable)) {
        return false;
    }

    std::vector<std::string> RemoveNames;
    if (Params.Contains("remove_components") && !Params["remove_components"].IsNull()) {
        if (!Params["remove_components"].IsArray()) {
            OutError = "'remove_components' must be a string array";
            return false;
        }
        for (const auto& Item : Params["remove_components"].Elements()) {
            if (!Item.IsString()) {
                OutError = "'remove_components' items must be strings";
                return false;
            }
            const std::string ComponentName = *Item.AsString();
            if (WorldRef.FindPoolByName(ComponentName) == nullptr) {
                OutError = std::format("unknown component type '{}'", ComponentName);
                return false;
            }
            RemoveNames.push_back(ComponentName);
        }
    }

    bool HasLookAt = false;
    core::WorldPosition64 TargetPosition{};
    if (Params.Contains("look_at") && !Params["look_at"].IsNull()) {
        std::string CoordinateError;
        if (!core::FieldCodec<core::WorldPosition64>::FromJson(Params["look_at"], TargetPosition, CoordinateError)) {
            OutError = std::format("look_at: {}", CoordinateError);
            return false;
        }
        HasLookAt = true;
    }

    if (!ValidateTransformParenting(WorldRef, Target, ComponentPatch, HasLookAt, OutError)) {
        return false;
    }
    OutError = WorldRef.FindMissingRequiredComponents(
        Target,
        ComponentPatch != nullptr ? core::Json(*ComponentPatch) : core::Json{},
        RemoveNames
    );
    if (!OutError.empty()) {
        return false;
    }

    // Phase 2: Commit validated mutations (the undo journal keeps the values they replace first).
    if (UndoJournal != nullptr) {
        RecordPatchForUndo(
            *UndoJournal,
            WorldRef,
            Target,
            (HasSetName || HasSetTag),
            ComponentPatch,
            RemoveNames,
            HasLookAt
        );
    }
    if (HasSetName) {
        auto& NameEntry = WorldRef.GetOrAdd<world::NameComponent>(Target);
        NameEntry.Name = std::move(NewName);
    }
    if (HasSetTag) {
        auto& NameEntry = WorldRef.GetOrAdd<world::NameComponent>(Target);
        NameEntry.Tag = std::move(NewTag);
    }

    // Each applied change is recorded right away (values as set, before any tick) for scene_save.
    world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    const core::Uuid TargetUuid = WorldRef.GetUuid(Target);
    if (HasSetName || HasSetTag) {
        SceneEdits.RecordNameAndTag(WorldRef, Target);
    }

    if (ComponentPatch != nullptr) {
        if (!WorldRef.ApplyEntityComponentsJson(Target, *ComponentPatch, OutError, core::FieldFlags::LiveTunable)) {
            return false;
        }
        for (const auto& [ComponentName, ComponentPayload] : ComponentPatch->Members()) {
            std::vector<std::string> Fields;
            if (ComponentPayload.IsObject()) {
                for (const auto& [FieldKey, FieldValue] : ComponentPayload.Members()) {
                    (void)FieldValue;
                    Fields.push_back(FieldKey);
                }
            }
            SceneEdits.RecordFields(WorldRef, Target, ComponentName, Fields);
        }
    }

    if (!RemoveNames.empty()) {
        if (!WorldRef.RemoveEntityComponentsByName(Target, RemoveNames, OutError)) {
            return false;
        }
        for (const std::string& ComponentName : RemoveNames) {
            SceneEdits.RecordComponentRemoved(TargetUuid, ComponentName);
        }
    }

    if (HasLookAt) {
        auto* Transform = WorldRef.TryGet<world::TransformComponent>(Target);
        if (Transform == nullptr) {
            Transform = &WorldRef.AddOrReplace<world::TransformComponent>(Target);
        }
        Transform->SetLookAt(TargetPosition);
        const std::array<std::string, 1> LookAtFields = {"rotation"};
        SceneEdits.RecordFields(WorldRef, Target, "Transform", LookAtFields);
    }

    // A body or character physics moves follows the edited Transform instead of keeping its own.
    if (HasLookAt || (ComponentPatch != nullptr && ComponentPatch->Contains("Transform"))) {
        TargetRuntime.FollowEditedTransform(Target);
    }

    WorldRef.SyncTransforms();
    OutResult = WorldRef.SerializeEntity(Target, core::FieldFlags::Inspectable);
    if (world::PrefabInstanceInfo Instance; world::FindPrefabInstanceOf(WorldRef, Target, Instance)) {
        // Shown before saving: scene_save writes this edit into the prefab, which every live instance then takes.
        OutResult["prefab_instance"] = core::Json{
            {"root_uuid", WorldRef.GetUuid(Instance.Root).ToString()},
            {"prefab", Instance.Prefab.GetPath()},
            {"live_instances", Instance.LiveInstanceCount},
        };
    }
    return true;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool AgentDispatcher::HandleSimStep(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    u64 Frames = 1;
    if (!ReadOptionalU64(Params, "frames", 1, Frames, OutError)) {
        return false;
    }
    if (Frames > 100000ULL) {
        OutError = "'frames' exceeds single-call safety cap (100000)";
        return false;
    }

    // Validate 'observe' before stepping: the step itself cannot be rolled back.
    const core::Json* Observe = nullptr;
    if (Params.Contains("observe") && !Params["observe"].IsNull()) {
        if (!ValidateObserveSpecification(Params["observe"], OutError)) {
            return false;
        }
        Observe = &Params["observe"];
    }

    const platform::InputActionMap& Actions = TargetRuntime.GetInputActionMap();
    core::Json ActionContexts = core::Json::MakeObject();
    core::Json AxisContexts = core::Json::MakeObject();

    std::vector<platform::InputFrame> StagedInputs;
    if (Params.Contains("inputs") && !Params["inputs"].IsNull()) {
        if (!Params["inputs"].IsArray()) {
            OutError = "'inputs' must be an array of InputFrame objects";
            return false;
        }
        StagedInputs.reserve(Params["inputs"].Size());
        for (const core::Json& InObject : Params["inputs"].Elements()) {
            if (!InObject.IsObject()) {
                OutError = "each entry in 'inputs' must be an object";
                return false;
            }
            platform::InputFrame Frame{};
            if (InObject.Contains("move_axis") && !InObject["move_axis"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["move_axis"], Frame.MoveAxis, Error)) {
                    OutError = std::format("inputs.move_axis: {}", Error);
                    return false;
                }
            }
            if (InObject.Contains("look_delta") && !InObject["look_delta"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["look_delta"], Frame.LookDelta, Error)) {
                    OutError = std::format("inputs.look_delta: {}", Error);
                    return false;
                }
            }
            if (!ReadOptionalF32(InObject, "left_trigger", 0.0f, Frame.LeftTrigger, OutError) ||
                !ReadOptionalF32(InObject, "right_trigger", 0.0f, Frame.RightTrigger, OutError) ||
                !ReadOptionalF32(InObject, "raw_left_trigger", 0.0f, Frame.RawLeftTrigger, OutError) ||
                !ReadOptionalF32(InObject, "raw_right_trigger", 0.0f, Frame.RawRightTrigger, OutError) ||
                !ReadOptionalBool(InObject, "has_gamepad_analog", false, Frame.HasGamepadAnalog, OutError)) {
                return false;
            }
            const bool ExplicitGamepadFlag =
                InObject.Contains("has_gamepad_analog") && !InObject["has_gamepad_analog"].IsNull();
            if (!ExplicitGamepadFlag &&
                ((InObject.Contains("raw_left_trigger") && !InObject["raw_left_trigger"].IsNull()) ||
                 (InObject.Contains("raw_right_trigger") && !InObject["raw_right_trigger"].IsNull()))) {
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("raw_left_stick") && !InObject["raw_left_stick"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["raw_left_stick"], Frame.RawLeftStick, Error)) {
                    OutError = std::format("inputs.raw_left_stick: {}", Error);
                    return false;
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("raw_right_stick") && !InObject["raw_right_stick"].IsNull()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["raw_right_stick"], Frame.RawRightStick, Error)) {
                    OutError = std::format("inputs.raw_right_stick: {}", Error);
                    return false;
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.Contains("keys") && !InObject["keys"].IsNull()) {
                if (!InObject["keys"].IsArray()) {
                    OutError = "'inputs.keys' must be an array of KeyCode names";
                    return false;
                }
                for (const auto& KeyName : InObject["keys"].Elements()) {
                    // The tool schema already refuses non-string entries.
                    const std::optional<platform::KeyCode> Key =
                        core::EnumFromName<platform::KeyCode>(*KeyName.AsString());
                    if (!Key) {
                        OutError = "unknown KeyCode name in 'inputs.keys'";
                        return false;
                    }
                    Frame.SetKeyDown(*Key, true);
                }
            }
            if (InObject.Contains("actions") && !InObject["actions"].IsNull()) {
                if (!InObject["actions"].IsArray()) {
                    OutError = "'inputs.actions' must be an array of input action names";
                    return false;
                }
                for (const auto& ActionName : InObject["actions"].Elements()) {
                    if (!ActionName.IsString()) {
                        OutError = "'inputs.actions' entries must be strings";
                        return false;
                    }
                    const auto& NameRef = *ActionName.AsString();
                    std::string Context;
                    if (!Actions.ApplyActionToFrame(NameRef, Frame, Context, OutError)) {
                        OutError = std::format("inputs.actions: {}", OutError);
                        return false;
                    }
                    ActionContexts[NameRef] = Context;
                }
            }
            if (InObject.Contains("axes") && !InObject["axes"].IsNull()) {
                if (!InObject["axes"].IsObject()) {
                    OutError = "'inputs.axes' must be an object of axis name -> number";
                    return false;
                }
                for (const auto& AxisItem : InObject["axes"].Members()) {
                    const std::string& AxisName = AxisItem.first;
                    const core::Json& AxisValue = AxisItem.second;
                    if (!AxisValue.IsNumber()) {
                        OutError = std::format("inputs.axes.{} must be a number", AxisName);
                        return false;
                    }
                    std::string Context;
                    if (!Actions
                             .ApplyAxisToFrame(AxisName, AxisValue.AsF32().value_or(0.0f), Frame, Context, OutError)) {
                        OutError = std::format("inputs.axes: {}", OutError);
                        return false;
                    }
                    AxisContexts[AxisName] = Context;
                }
            }
            u32 RepeatCount = 1u;
            if (!ReadOptionalU32(InObject, "repeat", 1u, RepeatCount, OutError)) {
                return false;
            }
            if (RepeatCount == 0u || RepeatCount > 10000u) {
                OutError = "'inputs.repeat' must be in 1..10000";
                return false;
            }
            if (StagedInputs.size() + RepeatCount > 100000u) {
                OutError = "total expanded 'inputs' count exceeds safety cap (100000)";
                return false;
            }
            for (u32 Rep = 0; Rep < RepeatCount; ++Rep) {
                StagedInputs.push_back(Frame);
            }
        }
    }

    for (const platform::InputFrame& Frame : StagedInputs) {
        TargetRuntime.GetPlatform().InjectInput(Frame);
    }

    // While the simulation is paused (DevTools F9), each requested frame advances one fixed tick at normal speed,
    // the same as DevTools F10, instead of running zero-dt ticks that change nothing.
    const bool Paused = TargetRuntime.IsSimulationPaused();
    if (Paused) {
        TargetRuntime.RequestSimulationStep(static_cast<u32>(Frames));
    }
    u64 Executed = TargetRuntime.StepFrames(Frames);
    if (Paused) {
        // A windowed runtime measures real time, so a frame can run no tick: keep stepping (bounded) until every
        // queued tick has run. Headless deterministic runs one tick per frame and never enters this loop.
        const u64 MaxExtraFrames = (Frames * 64ULL) + 64ULL;
        for (u64 Extra = 0; Extra < MaxExtraFrames && TargetRuntime.GetPendingSimulationSteps() > 0u; ++Extra) {
            if (!TargetRuntime.StepFrame()) {
                break;
            }
            ++Executed;
        }
    }
    const runtime::RuntimeStats& RStats = TargetRuntime.GetStats();
    OutResult = core::Json{
        {"frames_requested", Frames},
        {"frames_executed", Executed},
        {"total_frames", RStats.FramesExecuted},
        {"sim_ticks", RStats.SimTicksExecuted},
        {"simulation_paused", Paused},
    };
    if (Paused) {
        OutResult["paused_ticks_stepped"] = Frames - TargetRuntime.GetPendingSimulationSteps();
    }
    if (!ActionContexts.IsEmpty() || !AxisContexts.IsEmpty()) {
        // Which input context's binding each name resolved to (lets the agent spot a wrong-context guess).
        OutResult["resolved_inputs"] = {{"actions", std::move(ActionContexts)}, {"axes", std::move(AxisContexts)}};
    }
    if (Observe != nullptr) {
        OutResult["observe"] = BuildObservation(*Observe);
    }
    return true;
}

bool AgentDispatcher::ValidateObserveSpecification(const core::Json& Specification, std::string& OutError) {
    if (!Specification.IsObject()) {
        OutError = "'observe' must be an object";
        return false;
    }
    for (const auto& Item : Specification.Members()) {
        const std::string& Key = Item.first;
        const core::Json& Value = Item.second;
        if (Key == "entities") {
            if (!Value.IsArray()) {
                OutError = "'observe.entities' must be an array of names or {name|uuid} objects";
                return false;
            }
            for (const core::Json& Entry : Value.Elements()) {
                if (!Entry.IsString() && !Entry.IsObject()) {
                    OutError = "'observe.entities' entries must be a name string or an object";
                    return false;
                }
            }
        } else if (Key == "subsystems") {
            if (!Value.IsArray() || !std::ranges::all_of(Value.Elements(), [](const core::Json& V) {
                    return V.IsString();
                })) {
                OutError = "'observe.subsystems' must be an array of subsystem names";
                return false;
            }
        } else if (Key == "game" || Key == "input") {
            if (!Value.IsBool()) {
                OutError = std::format("'observe.{}' must be a boolean", Key);
                return false;
            }
        } else if (Key == "capture") {
            if (!Value.IsObject() && !Value.IsBool()) {
                OutError = "'observe.capture' must be a boolean or a render_capture params object";
                return false;
            }
        } else {
            OutError = std::format("unknown 'observe.{}' (expected entities, subsystems, game, input, capture)", Key);
            return false;
        }
    }
    return true;
}

core::Json AgentDispatcher::BuildObservation(const core::Json& Specification) {
    // Errors here are reported per item instead of failing the call, because the frames already ran.
    core::Json Out = core::Json::MakeObject();
    if (Specification.Contains("entities")) {
        core::Json Entities = core::Json::MakeArray();
        for (const core::Json& Item : Specification["entities"].Elements()) {
            const core::Json Query = Item.IsString() ? core::Json{{"name", Item}} : Item;
            core::Json Result;
            std::string Error;
            if (HandleEntityInspect(Query, Result, Error)) {
                Entities.PushBack(std::move(Result));
            } else {
                Entities.PushBack({{"query", Item}, {"error", Error}});
            }
        }
        Out["entities"] = std::move(Entities);
    }
    if (Specification.Contains("subsystems")) {
        core::Json Subsystems = core::Json::MakeObject();
        for (const core::Json& Name : Specification["subsystems"].Elements()) {
            core::Json Result;
            std::string Error;
            if (HandleSubsystemInspect({{"subsystem", Name}}, Result, Error)) {
                Subsystems[*Name.AsString()] = std::move(Result);
            } else {
                Subsystems[*Name.AsString()] = {{"error", Error}};
            }
        }
        Out["subsystems"] = std::move(Subsystems);
    }
    if (Specification["game"].AsBool().value_or(false)) {
        (void)TargetRuntime.InspectSubsystem("game", Out["game"]);
    }
    if (Specification["input"].AsBool().value_or(false)) {
        Out["input"] = TargetRuntime.GetInputActionMap().InspectLastResolved();
    }
    if (Specification.Contains("capture") &&
        !(Specification["capture"].IsBool() && !Specification["capture"].AsBool().value_or(false))) {
        const core::Json CaptureParams =
            Specification["capture"].IsObject() ? Specification["capture"] : core::Json::MakeObject();
        core::Json Result;
        std::string Error;
        if (HandleRenderCapture(CaptureParams, Result, Error)) {
            Out["capture"] = std::move(Result);
        } else {
            Out["capture"] = {{"error", Error}};
        }
    }
    return Out;
}

bool AgentDispatcher::HandleRenderCapture(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!TargetRuntime.IsGraphicsActive()) {
        OutError = "GPU rendering is inactive on this Runtime instance (start with --render or --window)";
        return false;
    }

    ScopedVisualizationMode CaptureMode(TargetRuntime.GetRenderTuning());
    if (!CaptureMode.Apply(Params, OutError)) {
        return false;
    }

    render::ImageRgba8 Captured{};
    if (!TargetRuntime.RenderAndCaptureOffscreen(Captured) || !Captured.IsValid()) {
        OutError = "Failed to render and read back offscreen RGBA8 frame";
        return false;
    }

    // Compute quick visual sanity telemetry (non-background pixels & mean luminance).
    u64 NonBackgroundPixels = 0;
    f64 LumaSum = 0.0;
    const usize PixelCount = static_cast<usize>(Captured.Width) * Captured.Height;
    for (usize Px = 0; Px < PixelCount; ++Px) {
        const u8 R = Captured.Pixels[Px * 4 + 0];
        const u8 G = Captured.Pixels[Px * 4 + 1];
        const u8 B = Captured.Pixels[Px * 4 + 2];
        // Clear color is roughly (13, 18, 28)
        if (std::abs(static_cast<i32>(R) - 13) > 4 || std::abs(static_cast<i32>(G) - 18) > 4 ||
            std::abs(static_cast<i32>(B) - 28) > 4) {
            ++NonBackgroundPixels;
        }
        const f64 Luma =
            (0.2126 * static_cast<f64>(R) + 0.7152 * static_cast<f64>(G) + 0.0722 * static_cast<f64>(B)) / 255.0;
        LumaSum += Luma;
    }

    const u32 CenterX = Captured.Width / 2u;
    const u32 CenterY = Captured.Height / 2u;
    const usize CenterOffset = (static_cast<usize>(CenterY) * Captured.Width + CenterX) * 4ULL;
    const core::Json CenterRgba = core::Json::MakeArray({
        Captured.Pixels[CenterOffset + 0],
        Captured.Pixels[CenterOffset + 1],
        Captured.Pixels[CenterOffset + 2],
        Captured.Pixels[CenterOffset + 3],
    });

    // Reproduction info (scene, camera, tick, Tuning, build) inside the PNG for capture_read / capture_restore.
    const std::string CaptureMetadataText = core::ToCanonicalJsonText(TargetRuntime.BuildCaptureMetadata());

    std::string ResolvedOutputPath;
    if (Params.Contains("output_path") && Params["output_path"].IsString() &&
        !Params["output_path"].AsString()->empty()) {
        ResolvedOutputPath = ResolveAgentWritePath(TargetRuntime, *Params["output_path"].AsString(), OutError);
        if (ResolvedOutputPath.empty()) {
            return false;
        }
        if (!render::SavePng(ResolvedOutputPath, Captured, CaptureMetadataText)) {
            OutError = std::format("Failed to save PNG to '{}'", *Params["output_path"].AsString());
            return false;
        }
    }

    OutResult = core::Json{
        {"width", Captured.Width},
        {"height", Captured.Height},
        {"output_path", ResolvedOutputPath},
        {"non_background_pixels", NonBackgroundPixels},
        {"mean_luminance", PixelCount > 0 ? (LumaSum / static_cast<f64>(PixelCount)) : 0.0},
        {"center_pixel_rgba", CenterRgba},
        {"visualization_mode", TargetRuntime.GetRenderTuning().ToJson()["render"]["visualization_mode"]},
    };

    if (Params.Contains("golden_path") && Params["golden_path"].IsString() &&
        !Params["golden_path"].AsString()->empty()) {
        const std::string RawGolden = *Params["golden_path"].AsString();
        const std::string GoldenToLoad = ResolveAgentReadPath(TargetRuntime, RawGolden, OutError);
        if (GoldenToLoad.empty()) {
            return false;
        }

        render::ImageRgba8 GoldenImage{};
        if (!render::LoadPng(GoldenToLoad, GoldenImage)) {
            OutError = std::format("Failed to load golden reference PNG '{}'", RawGolden);
            return false;
        }

        render::GoldenDiffThresholds Thresholds{};
        if (!ReadOptionalF64(Params, "max_rmse", Thresholds.MaxRmse, Thresholds.MaxRmse, OutError) ||
            !ReadOptionalF64(Params, "min_ssim", Thresholds.MinSsim, Thresholds.MinSsim, OutError)) {
            return false;
        }

        render::ImageRgba8 Heatmap{};
        const bool WantDiffImage = Params.Contains("diff_output_path") && Params["diff_output_path"].IsString() &&
            !Params["diff_output_path"].AsString()->empty();
        std::string DiffPath;
        if (WantDiffImage) {
            DiffPath = ResolveAgentWritePath(TargetRuntime, *Params["diff_output_path"].AsString(), OutError);
            if (DiffPath.empty()) {
                return false;
            }
        }
        const render::ImageDiffResult Diff =
            render::CompareGoldenImage(Captured, GoldenImage, Thresholds, WantDiffImage ? &Heatmap : nullptr);

        if (WantDiffImage && Heatmap.IsValid()) {
            if (!render::SavePng(DiffPath, Heatmap)) {
                OutError = std::format("Failed to write the golden diff image '{}'", DiffPath);
                return false;
            }
            OutResult["diff_output_path"] = DiffPath;
        }
        OutResult["golden_diff"] = Diff.ToJson();
    }

    bool IncludeBase64 = false;
    if (!ReadOptionalBool(Params, "include_base64", false, IncludeBase64, OutError)) {
        return false;
    }
    if (IncludeBase64) {
        std::vector<u8> PngBytes;
        if (!render::EncodePng(Captured, CaptureMetadataText, PngBytes)) {
            OutError = "Failed to encode the capture as PNG for include_base64";
            return false;
        }
        OutResult["png_base64"] = EncodeBase64(PngBytes);
    }

    return true;
}

bool AgentDispatcher::HandleCaptureRead(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    core::Json Metadata;
    if (!ReadCaptureMetadataParam(Params, Metadata, OutError)) {
        return false;
    }
    OutResult = core::Json{{"metadata", std::move(Metadata)}};
    return true;
}

bool AgentDispatcher::HandleCaptureRestore(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    core::Json Metadata;
    if (!ReadCaptureMetadataParam(Params, Metadata, OutError)) {
        return false;
    }
    bool LoadScene = true;
    if (!ReadOptionalBool(Params, "load_scene", true, LoadScene, OutError)) {
        return false;
    }

    std::string ScenePath;
    if (Metadata.Contains("scene") && Metadata["scene"].IsString()) {
        ScenePath = *Metadata["scene"].AsString();
    }
    bool SceneLoaded = false;
    if (LoadScene && !ScenePath.empty()) {
        if (ResolveAgentReadPath(TargetRuntime, ScenePath, OutError).empty()) {
            OutError += "; pass load_scene=false to restore onto the scene that is already loaded";
            return false;
        }
        if (!TargetRuntime.LoadScene(ScenePath, OutError)) {
            return false;
        }
        SceneLoaded = true;
    }

    core::Json Applied;
    if (!TargetRuntime.ApplyCaptureView(Metadata, Applied, OutError)) {
        return false;
    }

    const core::BuildInfo Build = core::GetBuildInfo();
    std::string CapturedCommit;
    std::string CapturedConfig;
    if (Metadata.Contains("build") && Metadata["build"].IsObject()) {
        const core::Json& BuildJson = Metadata["build"];
        if (BuildJson.Contains("commit") && BuildJson["commit"].IsString()) {
            CapturedCommit = *BuildJson["commit"].AsString();
        }
        if (BuildJson.Contains("config") && BuildJson["config"].IsString()) {
            CapturedConfig = *BuildJson["config"].AsString();
        }
    }
    OutResult = std::move(Applied);
    OutResult["scene"] = ScenePath;
    OutResult["scene_loaded"] = SceneLoaded;
    OutResult["captured_build"] = Metadata.Contains("build") ? Metadata["build"] : core::Json(nullptr);
    OutResult["current_build"] = {
        {"commit", Build.Commit},
        {"dirty", Build.Dirty},
        {"config", Build.Config},
    };
    OutResult["same_commit"] = !CapturedCommit.empty() && CapturedCommit == Build.Commit;
    OutResult["same_config"] = !CapturedConfig.empty() && CapturedConfig == Build.Config;
    return true;
}

bool AgentDispatcher::ReadCaptureMetadataParam(
    const core::Json& Params,
    core::Json& OutMetadata,
    std::string& OutError
) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        OutError = "missing string parameter 'path' (a capture PNG, e.g. 'captures/<name>.png')";
        return false;
    }
    const auto& Path = *Params["path"].AsString();
    const std::string Physical = ResolveAgentReadPath(TargetRuntime, Path, OutError);
    if (Physical.empty()) {
        return false;
    }
    std::string Text;
    if (!render::ReadPngCaptureMetadata(Physical, Text)) {
        OutError = std::format(
            "'{}' has no '{}' capture metadata (not a PNG, or saved by something other than the engine)",
            Path,
            render::CaptureMetadataPngKey
        );
        return false;
    }
    OutMetadata = core::Json::Parse(Text).value_or(core::Json());
    if (!OutMetadata.IsObject()) {
        OutError = std::format("'{}' capture metadata is not a JSON object", Path);
        return false;
    }
    return true;
}

bool AgentDispatcher::HandlePerformanceSnapshot(
    const core::Json& Params,
    core::Json& OutResult,
    std::string& OutError
) {
    bool ResetPeaks = false;
    if (!ReadOptionalBool(Params, "reset_peaks", false, ResetPeaks, OutError)) {
        return false;
    }
    bool IncludeGpu = true;
    if (!ReadOptionalBool(Params, "gpu", true, IncludeGpu, OutError)) {
        return false;
    }
    OutResult = TargetRuntime.CapturePerformanceSnapshot(ResetPeaks, IncludeGpu);
    return true;
}

bool AgentDispatcher::HandleSceneLoad(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        OutError = "missing string parameter 'path'";
        return false;
    }
    const auto& Path = *Params["path"].AsString();
    if (ResolveAgentReadPath(TargetRuntime, Path, OutError).empty()) {
        return false;
    }
    if (!TargetRuntime.LoadScene(Path, OutError)) {
        return false;
    }
    PLANA_LOG_INFO(Agent, "Loaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    OutResult = core::Json{
        {"loaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
    return true;
}

bool AgentDispatcher::HandleSceneSave(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        OutError = "missing string parameter 'path'";
        return false;
    }
    const auto& Path = *Params["path"].AsString();
    const std::string PhysicalPath = ResolveAgentWritePath(TargetRuntime, Path, OutError);
    if (PhysicalPath.empty()) {
        return false;
    }
    const usize EditedEntities = TargetRuntime.GetSceneEdits().GetEntityCount();
    if (UndoJournal != nullptr) {
        // Prefab files the save will write (edits inside instances) can be put back by undo; the scene file cannot.
        world::SceneEditSet Preview = TargetRuntime.GetSceneEdits();
        std::vector<world::PrefabPatchBack> Planned;
        std::string PreviewError;
        if (world::TakePrefabPatchBacks(
                TargetRuntime.GetWorld(),
                TargetRuntime.GetVfs(),
                Preview,
                Planned,
                PreviewError
            )) {
            for (const world::PrefabPatchBack& Patch : Planned) {
                UndoJournal->BeforePrefabFileWrite(
                    TargetRuntime.GetVfs().ResolveMountedWritePath(Patch.Prefab.GetPath())
                );
            }
        }
    }
    std::vector<core::Uuid> Skipped;
    std::vector<world::PrefabPatchBack> Prefabs;
    if (!TargetRuntime.SaveScene(Path, OutError, &Skipped, &Prefabs)) {
        return false;
    }
    core::Json PrefabsJson = core::Json::MakeArray();
    for (const world::PrefabPatchBack& Patch : Prefabs) {
        PrefabsJson.PushBack(core::Json{{"path", Patch.Prefab.GetPath()}, {"live_instances", Patch.InstanceCount}});
    }
    core::Json SkippedJson = core::Json::MakeArray();
    for (const core::Uuid& Id : Skipped) {
        SkippedJson.PushBack(Id.ToString());
    }
    OutResult = core::Json{
        {"saved", true},
        {"path", PhysicalPath},
        {"edited_entities", EditedEntities},
        {"skipped_uuids", std::move(SkippedJson)},
        {"prefabs", std::move(PrefabsJson)},
    };
    return true;
}

bool AgentDispatcher::HandleSceneReload(const core::Json& /*Params*/, core::Json& OutResult, std::string& OutError) {
    // Copy: LoadScene replaces the loaded path it is read from.
    const std::string Path = TargetRuntime.GetLoadedScenePath();
    if (Path.empty()) {
        OutError = "no scene file is loaded (scene_clear leaves none); use scene_load with a path";
        return false;
    }
    const usize DiscardedEdits = TargetRuntime.GetSceneEdits().GetEntityCount();
    if (!TargetRuntime.LoadScene(Path, OutError)) {
        return false;
    }
    PLANA_LOG_INFO(Agent, "Reloaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    OutResult = core::Json{
        {"reloaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
        {"discarded_edited_entities", DiscardedEdits},
    };
    return true;
}

bool AgentDispatcher::HandleSceneClear(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string NewName;
    if (!ReadOptionalString(Params, "scene_name", "empty", NewName, OutError)) {
        return false;
    }
    TargetRuntime.ClearWorldScene(NewName);
    OutResult = core::Json{
        {"cleared", true},
        {"scene_name", NewName},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
    return true;
}

bool AgentDispatcher::HandleTimeline(
    std::string_view Action,
    const core::Json& Params,
    core::Json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    // Target: uuid / name, or the first timeline in entity order.
    world::EntityId Entity{};
    const bool Explicit =
        (Params.Contains("uuid") && !Params["uuid"].IsNull()) || (Params.Contains("name") && !Params["name"].IsNull());
    if (Explicit) {
        if (!ResolveTargetEntity(WorldRef, Params, Entity, OutError)) {
            return false;
        }
    } else {
        WorldRef.Each<world::TimelineComponent>([&](world::EntityId Candidate, world::TimelineComponent&) {
            if (!Entity.IsValid()) {
                Entity = Candidate;
            }
        });
    }
    auto* Timeline = WorldRef.TryGet<world::TimelineComponent>(Entity);
    if (Timeline == nullptr) {
        OutError = Explicit ? "target entity has no Timeline component" : "the world has no Timeline entity";
        return false;
    }

    if (Action == "seek") {
        f64 Sec = 0.0;
        if (!Params.Contains("time_sec")) {
            OutError = "timeline_seek requires 'time_sec'";
            return false;
        }
        if (!ReadOptionalF64(Params, "time_sec", 0.0, Sec, OutError)) {
            return false;
        }
        if (Sec < 0.0 || Sec > 86400.0) {
            OutError = "'time_sec' must be within [0, 86400]";
            return false;
        }
        bool Play = Timeline->Playing;
        if (Params.Contains("play") && !Params["play"].IsNull()) {
            if (!Params["play"].IsBool()) {
                OutError = "'play' must be a boolean";
                return false;
            }
            Play = Params["play"].AsBool().value_or(false);
        }
        WorldRef.SendRequest(
            world::TimelineSeekRequest{.Target = WorldRef.MakeRef(Entity), .TimeSec = static_cast<f32>(Sec)}
        );
        Timeline->Playing = Play;
    } else if (Action == "play") {
        Timeline->Playing = true;
    } else if (Action == "pause") {
        Timeline->Playing = false;
    }

    const auto RefJson = [&WorldRef](const world::EntityRef& Ref) {
        const world::EntityId Resolved = WorldRef.Resolve(Ref);
        const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(Resolved);
        return core::Json{
            {"uuid", Ref.IsSet() ? Ref.Id.ToString() : std::string{}},
            {"resolved", Resolved.IsValid()},
            {"name", NameEntry != nullptr ? NameEntry->Name : std::string{}},
        };
    };
    const auto* Clock = WorldRef.TryGetResource<world::AudioClock>();
    // Before the timeline's first tick there is no runtime state yet: report zero time, nothing loaded.
    const world::TimelineRuntimeComponent NotStepped{};
    const auto* TimelineRunPtr = WorldRef.TryGet<world::TimelineRuntimeComponent>(Entity);
    const world::TimelineRuntimeComponent& TimelineRun = (TimelineRunPtr != nullptr) ? *TimelineRunPtr : NotStepped;
    OutResult = core::Json{
        {"uuid", WorldRef.GetUuid(Entity).ToString()},
        {"playing", Timeline->Playing && !TimelineRun.AtEnd},
        {"time_sec", TimelineRun.TimeSec},
        {"duration_sec", TimelineRun.DurationSec},
        {"clip_path", Timeline->ClipPath},
        {"camera_clip_path", Timeline->CameraClipPath},
        {"audio_path", Timeline->AudioPath},
        {"clip_ready", TimelineRun.ClipReady},
        {"audio_ready", TimelineRun.AudioReady},
        {"cut_count", TimelineRun.CutCount},
        {"seek_count", TimelineRun.SeekCount},
        {"audio_clock",
         {
             {"frames", (Clock != nullptr) ? Clock->Frames : 0u},
             {"seconds", (Clock != nullptr) ? Clock->GetSec() : 0.0},
             {"sample_rate", (Clock != nullptr) ? Clock->SampleRate : 0u},
         }},
        {"bindings",
         {
             {"performer", RefJson(Timeline->Performer)},
             {"camera", RefJson(Timeline->Camera)},
             {"light", RefJson(Timeline->Light)},
         }},
    };
    return true;
}

bool AgentDispatcher::HandleTuningGet(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string Domain = "all";
    if (!ReadOptionalString(Params, "domain", "all", Domain, OutError)) {
        return false;
    }
    return TargetRuntime.GetTuningDomainRegistry().InspectDomain(Domain, OutResult, OutError);
}

bool AgentDispatcher::HandleTuningPatch(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    // The tool schema already refused other keys, non-string 'domain' / 'profile' and a missing 'domain' or a missing
    // or non-object 'patch'.
    const std::string Domain = *Params["domain"].AsString();
    const std::string ProfileName = Params.StringOr("profile");
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeTuningPatch(TargetRuntime, Domain);
    }
    return TargetRuntime.GetTuningDomainRegistry()
        .PatchDomain(Domain, Params["patch"], ProfileName, OutResult, OutError);
}

bool AgentDispatcher::HandleMaterial(
    std::string_view Action,
    const core::Json& Params,
    core::Json& OutResult,
    std::string& OutError
) {
    if (Action == "inspect") {
        std::string Target;
        if (!ReadOptionalString(Params, "target", {}, Target, OutError)) {
            return false;
        }
        return TargetRuntime.InspectMaterials(Target, OutResult, OutError);
    }
    std::string Path;
    if (!ReadOptionalString(Params, "path", {}, Path, OutError)) {
        return false;
    }
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeMaterialChange(TargetRuntime);
    }
    if (Action == "reset") {
        OutResult = core::Json{{"reset", TargetRuntime.ResetMaterialOverrides(Path)}};
        return true;
    }
    if (Path.empty()) {
        OutError = "material_patch needs path (<model>/mat_<n>, from material_inspect)";
        return false;
    }
    if (!Params.Contains("fields")) {
        OutError = "material_patch needs fields (an object of .cook.json material keys)";
        return false;
    }
    return TargetRuntime.PatchMaterial(Path, Params["fields"], OutResult, OutError);
}

namespace {

// Reads the optional "category" parameter: a LogCategory name such as "Physics". OutCategory stays empty when the
// parameter is missing.
bool ReadOptionalLogCategory(
    const core::Json& Params,
    std::optional<core::LogCategory>& OutCategory,
    std::string& OutError
) {
    std::string Name;
    if (!ReadOptionalString(Params, "category", {}, Name, OutError)) {
        return false;
    }
    OutCategory.reset();
    if (Name.empty()) {
        return true;
    }
    OutCategory = core::EnumFromName<core::LogCategory>(Name);
    if (!OutCategory.has_value()) {
        OutError = std::format("unknown category '{}'", Name);
        return false;
    }
    return true;
}

// {"Core": "info", ...}: each category's current minimum level.
core::Json LogMinLevelsJson() {
    core::Json MinLevels = core::Json::MakeObject();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        MinLevels[std::string(core::Logger::CategoryToString(Category))] =
            core::ToLowerAscii(core::Logger::LevelToString(core::Logger::GetMinLevel(Category)));
    }
    return MinLevels;
}

}  // namespace

bool AgentDispatcher::HandleLogRead(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    u64 AfterSequence = 0;
    u32 Limit = 50;
    std::string LevelName;
    std::string Contains;
    std::optional<core::LogCategory> OnlyCategory;
    if (!ReadOptionalU64(Params, "after_sequence", 0u, AfterSequence, OutError) ||
        !ReadOptionalU32(Params, "limit", 50u, Limit, OutError) ||
        !ReadOptionalString(Params, "min_level", "warn", LevelName, OutError) ||
        !ReadOptionalString(Params, "contains", {}, Contains, OutError) ||
        !ReadOptionalLogCategory(Params, OnlyCategory, OutError)) {
        return false;
    }
    core::LogLevel MinLevel = core::LogLevel::Warn;
    if (!core::TryParseLogLevel(LevelName, MinLevel)) {
        OutError = std::format("unknown min_level '{}' (debug, info, warn, error, fatal)", LevelName);
        return false;
    }
    if (Limit < 1u || Limit > 500u) {
        OutError = std::format("'limit' must be 1-500, got {}", Limit);
        return false;
    }

    const core::LogHistory& History = TargetRuntime.GetLogHistory();
    // Read everything after the cursor first, so `contains` filters before the limit keeps the newest matches.
    const bool Filtered = !Contains.empty() || OnlyCategory.has_value();
    core::LogHistoryReadResult Read = History.Read(AfterSequence, MinLevel, Filtered ? 100000u : Limit);
    if (Filtered) {
        std::erase_if(Read.Entries, [&Contains, &OnlyCategory](const core::LogHistoryEntry& Entry) {
            if (OnlyCategory.has_value() && Entry.Category != *OnlyCategory) {
                return true;
            }
            return !Contains.empty() && Entry.Message.find(Contains) == std::string::npos &&
                core::Logger::CategoryToString(Entry.Category).find(Contains) == std::string_view::npos &&
                Entry.SystemName.find(Contains) == std::string::npos;
        });
        if (Read.Entries.size() > Limit) {
            Read.OmittedCount = Read.Entries.size() - Limit;
            Read.Entries.erase(Read.Entries.begin(), Read.Entries.end() - static_cast<std::ptrdiff_t>(Limit));
        } else {
            Read.OmittedCount = 0;
        }
    }

    core::Json Lines = core::Json::MakeArray();
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        core::Json Line{
            {"sequence", Entry.Sequence},
            {"level", std::string(core::Logger::LevelToString(Entry.Level))},
            {"category", std::string(core::Logger::CategoryToString(Entry.Category))},
            {"message", Entry.Message},
        };
        if (!Entry.Source.empty()) {
            Line["source"] = Entry.Source;
        }
        if (!Entry.SystemName.empty()) {
            Line["system"] = Entry.SystemName;
            Line["tick"] = Entry.SimTick;
        }
        Lines.PushBack(std::move(Line));
    }
    OutResult = core::Json{
        {"lines", std::move(Lines)},
        {"last_sequence", Read.LastSequence},
        {"omitted", Read.OmittedCount},
        {"dropped", Read.DroppedCount},
        {"warnings_since", History.CountAfter(AfterSequence, core::LogLevel::Warn)},
        {"errors_since",
         History.CountAfter(AfterSequence, core::LogLevel::Error) +
             History.CountAfter(AfterSequence, core::LogLevel::Fatal)},
        {"min_levels", LogMinLevelsJson()},
    };
    return true;
}

bool AgentDispatcher::HandleWorldSendRequest(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    std::string TypeName;
    if (!ReadOptionalString(Params, "type", {}, TypeName, OutError)) {
        return false;
    }
    const core::Json Fields = Params.Contains("fields") ? Params["fields"] : core::Json::MakeObject();
    if (!WorldRef.SendRequestJson(TypeName, Fields, OutError)) {
        std::string Known;
        for (const core::TypeDescriptor* Description : WorldRef.GetRequestTypes()) {
            Known += Known.empty() ? Description->Name : ", " + Description->Name;
        }
        OutError = std::format("{} (request types: {})", OutError, Known);
        return false;
    }
    OutResult = core::Json{{"sent", true}, {"type", TypeName}};
    return true;
}

bool AgentDispatcher::HandleLogSetLevel(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string LevelName;
    std::optional<core::LogCategory> OnlyCategory;
    if (!ReadOptionalString(Params, "level", {}, LevelName, OutError) ||
        !ReadOptionalLogCategory(Params, OnlyCategory, OutError)) {
        return false;
    }
    core::LogLevel Level = core::LogLevel::Info;
    if (!core::TryParseLogLevel(LevelName, Level)) {
        OutError = std::format("log_set_level needs level (debug, info, warn, error, fatal), got '{}'", LevelName);
        return false;
    }
    if (OnlyCategory.has_value()) {
        core::Logger::SetMinLevel(*OnlyCategory, Level);
    } else {
        core::Logger::SetMinLevel(Level);
    }
    OutResult = core::Json{{"min_levels", LogMinLevelsJson()}};
    return true;
}

bool AgentDispatcher::HandleSimSetSpeed(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!Params.Contains("speed")) {
        OutError = std::format(
            "sim_set_speed needs speed ({} to {}; 1 = normal, 0.25 = quarter speed, 2 = double)",
            runtime::Runtime::MinPlaySpeed,
            runtime::Runtime::MaxPlaySpeed
        );
        return false;
    }
    f64 Speed = 1.0;
    if (!ReadOptionalF64(Params, "speed", 1.0, Speed, OutError)) {
        return false;
    }
    if (Speed < runtime::Runtime::MinPlaySpeed || Speed > runtime::Runtime::MaxPlaySpeed) {
        OutError = std::format(
            "speed must be between {} and {}",
            runtime::Runtime::MinPlaySpeed,
            runtime::Runtime::MaxPlaySpeed
        );
        return false;
    }
    const f64 Previous = TargetRuntime.GetPlaySpeed();
    TargetRuntime.SetPlaySpeed(Speed);
    OutResult = core::Json{
        {"speed", TargetRuntime.GetPlaySpeed()},
        {"previous_speed", Previous},
        {"paused", TargetRuntime.IsSimulationPaused()},
    };
    return true;
}

bool AgentDispatcher::HandleDebugDraw(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string Kind;
    u32 Duration = 1u;
    bool DepthTest = true;
    if (!ReadOptionalString(Params, "kind", "line", Kind, OutError) ||
        !ReadOptionalU32(Params, "duration_frames", 1u, Duration, OutError) ||
        !ReadOptionalBool(Params, "depth_test", true, DepthTest, OutError)) {
        return false;
    }

    core::Vec4 Color{0.25f, 0.95f, 0.40f, 1.0f};
    if (Params.Contains("color")) {
        std::string Error;
        if (!core::FieldCodec<core::Vec4>::FromJson(Params["color"], Color, Error)) {
            OutError = std::format("color: {}", Error);
            return false;
        }
    }

    world::DebugDrawBuffer& Debug = TargetRuntime.GetWorld().GetDebugDraw();
    if (Kind == "clear") {
        Debug.Clear();
    } else if (Kind == "line") {
        core::WorldPosition64 Start{};
        core::WorldPosition64 End{};
        std::string Error;
        if (!Params.Contains("start") || !Params.Contains("end") ||
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["start"], Start, Error) ||
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["end"], End, Error)) {
            OutError = "line requires valid 'start' and 'end' WorldPosition64 [x, y, z] arrays";
            return false;
        }
        Debug.AddLine(Start, End, Color, DepthTest, Duration);
    } else if (Kind == "box") {
        core::WorldPosition64 Center{};
        core::Vec3 HalfExtents{0.5f, 0.5f, 0.5f};
        std::string Error;
        if (Params.Contains("center") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["center"], Center, Error)) {
            OutError = std::format("center: {}", Error);
            return false;
        }
        if (Params.Contains("half_extents") &&
            !core::FieldCodec<core::Vec3>::FromJson(Params["half_extents"], HalfExtents, Error)) {
            OutError = std::format("half_extents: {}", Error);
            return false;
        }
        Debug.AddWireBox(Center, HalfExtents, core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, Color, DepthTest, Duration);
    } else if (Kind == "sphere") {
        core::WorldPosition64 Center{};
        std::string Error;
        if (Params.Contains("center") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["center"], Center, Error)) {
            OutError = std::format("center: {}", Error);
            return false;
        }
        f32 Radius = 0.5f;
        if (!ReadOptionalF32(Params, "radius", 0.5f, Radius, OutError)) {
            return false;
        }
        Debug.AddWireSphere(Center, Radius, Color, 16, DepthTest, Duration);
    } else if (Kind == "axes") {
        core::WorldPosition64 Origin{};
        std::string Error;
        if (Params.Contains("origin") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["origin"], Origin, Error)) {
            OutError = std::format("origin: {}", Error);
            return false;
        }
        f32 Length = 1.5f;
        if (!ReadOptionalF32(Params, "length", 1.5f, Length, OutError)) {
            return false;
        }
        Debug.AddWorldAxes(Origin, Length, DepthTest, Duration);
    } else {
        OutError = std::format("unknown debug_draw kind '{}'", Kind);
        return false;
    }

    OutResult = Debug.Inspect();
    return true;
}

const char* AgentToolKindToString(AgentToolKind Kind) noexcept {
    switch (Kind) {
        case AgentToolKind::Query:
            return "query";
        case AgentToolKind::Edit:
            return "edit";
        case AgentToolKind::Control:
            return "control";
    }
    return "control";
}

namespace {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
std::vector<AgentToolSpecification> BuildToolCatalogForWorld(const world::World& SourceWorld) {
    core::Json ComponentProperties = core::Json::MakeObject();
    for (const core::TypeDescriptor* Description : SourceWorld.GetRegisteredComponents()) {
        if (Description->Name != "Name") {
            ComponentProperties[Description->Name] = Description->BuildJsonSchema();
        }
    }
    const core::Json ComponentsMapSchema{
        {"type", "object"},
        {"properties", ComponentProperties},
        {"additionalProperties", false},
    };
    const core::Json Vector2Schema{
        {"type", "array"},
        {"items", {{"type", "number"}}},
        {"minItems", 2},
        {"maxItems", 2},
    };
    const core::Json WorldPositionSchema{
        {"type", "array"},
        {"items", {{"type", "number"}}},
        {"minItems", 3},
        {"maxItems", 3},
    };

    std::vector<AgentToolSpecification> Tools;
    core::Json SubsystemTargets = core::Json::MakeArray({"all", "agent"});
    for (const std::string_view Name : runtime::Runtime::GetSubsystemNames()) {
        SubsystemTargets.PushBack(Name);
    }
    core::Json LogCategoryNames = core::Json::MakeArray();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        LogCategoryNames.PushBack(std::string(core::Logger::CategoryToString(Category)));
    }
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "world_query",
            .Description = "Query alive ECS entities, component values, and registered component schemas",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"with_components", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                     {"without_components", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                     {"name", {{"type", "string"}}},
                     {"name_contains", {{"type", "string"}}},
                     {"tag", {{"type", "string"}}},
                     {"uuid", {{"type", "string"}}},
                     {"include_components", {{"type", "boolean"}}},
                     {"include_schemas", {{"type", "boolean"}}},
                     {"limit", {{"type", "integer"}, {"minimum", 1}}},
                     {"offset", {{"type", "integer"}, {"minimum", 0}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "subsystem_inspect",
            .Description =
                "Inspect live engine subsystem state as structured JSON ('all' = every subsystem). 'game' returns "
                "the game module's rule state (IGameModule::Inspect). One entity's state is entity_inspect",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"subsystem", {{"type", "string"}, {"enum", SubsystemTargets}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "entity_inspect",
            .Description = "Inspect one entity by uuid or unique name: its components (world) and its live engine "
                           "state (physics: Jolt body/character/ragdoll; anim: graph, blend space, IK, retarget, "
                           "morphs)",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"uuid", {{"type", "string"}}},
                     {"name", {{"type", "string"}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "entity_spawn",
            .Description = "Spawn an ECS entity in WorldPosition64 coordinates with declarative components. Axes: "
                           "right-handed, +Y up, meters; every entity (cameras too) faces local -Z, right is local "
                           "+X. look_at turns local -Z toward the point",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"name", {{"type", "string"}}},
                     {"tag", {{"type", "string"}}},
                     {"uuid", {{"type", "string"}}},
                     {"components", ComponentsMapSchema},
                     {"look_at", WorldPositionSchema},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "prefab_spawn",
            .Description =
                "Spawn a whole prefab instance (engine:// or game://prefabs/<name>.prefab.json) in "
                "WorldPosition64 coordinates. The file and every instance uuid are checked first; on any "
                "error nothing is spawned. Returns the root entity and entity_uuids of the instance. "
                "look_at turns the root's local -Z toward the point. parent (an entity uuid) attaches the root "
                "to that entity; position is then relative to it and look_at is refused",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"prefab", {{"type", "string"}}},
                     {"name", {{"type", "string"}}},
                     {"uuid", {{"type", "string"}}},
                     {"parent", {{"type", "string"}}},
                     {"position", WorldPositionSchema},
                     {"look_at", WorldPositionSchema},
                 }},
                {"required", {"prefab"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "prefab_create",
            .Description = "Save an entity and its children as a new prefab file (engine:// or "
                           "game://prefabs/<name>.prefab.json; an existing file is refused) and turn them into an "
                           "instance of it: the root keeps its uuid, name, placement and parent, the children get "
                           "prefab instance uuids. Entities already in a prefab instance, or links to entities outside "
                           "the selection, are refused. Writes the file right away; the scene records the instance "
                           "root for scene_save",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"uuid", {{"type", "string"}}}, {"path", {{"type", "string"}}}}},
                {"required", {"uuid", "path"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "prefab_thumbnail",
            .Description = "Render a thumbnail PNG of a prefab: spawns it at its own position, frames it with the "
                           "active camera from the front, captures, then removes the instance and puts the camera "
                           "back. Meant for engine://scenes/prefab_thumbnail.scene.json (a camera and a light only). "
                           "output_path is a logical VFS path such as 'captures/thumbnails/<name>.png'",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"prefab", {{"type", "string"}}}, {"output_path", {{"type", "string"}}}}},
                {"required", {"prefab", "output_path"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "entity_patch",
            .Description = "Modify an existing entity by uuid or unique name (partial field patch). Removing "
                           "an entity is entity_despawn. Axes: right-handed, +Y up, meters; "
                           "every entity (cameras too) faces local -Z, "
                           "right is local +X. look_at turns local -Z toward the point",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"uuid", {{"type", "string"}}},
                     {"name", {{"type", "string"}}},
                     {"set_name", {{"type", "string"}}},
                     {"set_tag", {{"type", "string"}}},
                     {"components", ComponentsMapSchema},
                     {"remove_components", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                     {"look_at", WorldPositionSchema},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Edit,
            .Name = "entity_despawn",
            .Description = "Despawn an entity by uuid or unique name, with its children (entities whose ChildOf "
                           "chain leads to it); returns every removed uuid in despawned_uuids",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"uuid", {{"type", "string"}}},
                     {"name", {{"type", "string"}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "sim_step",
            .Description =
                "Advance deterministic fixed-timestep simulation by N frames with optional per-frame inputs, "
                "then optionally observe the result in the same call. Each inputs[] entry is one frame "
                "(repeat=N for N frames): raw fields (move_axis, look_delta, triggers, keys: KeyCode names such as "
                "\"KeyW\", \"Space\", \"GamepadSouth\") and/or "
                "input action names (actions: [\"jump\"], axes: {\"throttle\": 1.0}), resolved against the "
                "active input context, then Default, then other contexts. observe: {entities, subsystems, "
                "game, input, capture}. While the simulation is paused (DevTools), each frame advances one tick "
                "and the simulation stays paused.",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"frames", {{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}}},
                     {"inputs",
                      {{"type", "array"},
                       {"items",
                        {{"type", "object"},
                         {"properties",
                          {
                              {"move_axis", Vector2Schema},
                              {"look_delta", Vector2Schema},
                              {"left_trigger", {{"type", "number"}}},
                              {"right_trigger", {{"type", "number"}}},
                              {"raw_left_trigger", {{"type", "number"}}},
                              {"raw_right_trigger", {{"type", "number"}}},
                              {"has_gamepad_analog", {{"type", "boolean"}}},
                              {"raw_left_stick", Vector2Schema},
                              {"raw_right_stick", Vector2Schema},
                              {"actions", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                              {"axes", {{"type", "object"}, {"additionalProperties", {{"type", "number"}}}}},
                              {"keys", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                              {"repeat", {{"type", "integer"}, {"minimum", 1}, {"maximum", 10000}}},
                          }}}}}},
                     {"observe",
                      {{"type", "object"},
                       {"properties",
                        {
                            {"entities", {{"type", "array"}}},
                            {"subsystems", {{"type", "array"}, {"items", {{"type", "string"}}}}},
                            {"game", {{"type", "boolean"}}},
                            {"input", {{"type", "boolean"}}},
                            {"capture", {{"type", {"boolean", "object"}}}},
                        }}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "world_send_request",
            .Description =
                "Send a one-shot command to an engine system, the same request game code sends with "
                "World::SendRequest (start a roll: type AnimationActionRequest, fields {target: <uuid>, "
                "state_name: \"Rolling\"}). The next tick's consumer takes it; nothing is saved to the scene. "
                "world_query include_schemas lists every request type and its fields under request_schemas",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"type", {{"type", "string"}}},
                     {"fields", {{"type", "object"}}},
                 }},
                {"required", {"type"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "sim_set_speed",
            .Description =
                "Set how fast the game plays for watching: 1 normal, below 1 slow motion (each tick advances "
                "less time), above 1 fast forward (more ticks per frame). Range 0.05 to 4; sound plays only "
                "at 1. The person changes it with F7/F8 in DevTools; set it back to 1 when you are done. "
                "Headless runs (deterministic clock) keep one tick per sim_step frame and ignore fast forward",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"speed", {{"type", "number"}, {"minimum", 0.05}, {"maximum", 4.0}}}}},
                {"required", {"speed"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "render_capture",
            .Description = "Render the current scene offscreen, save PNG, and optionally run Golden Image "
                           "SSIM/RMSE verification. Paths are logical VFS paths only: write PNGs under "
                           "'captures/<name>.png' (absolute and '..' paths are rejected). visualization_mode renders "
                           "this one capture in a Visualization mode and then restores the current one: Lit, Unlit, "
                           "BaseColor, LightingOnly, DetailLighting, WorldNormal, OrmMaterial, Roughness, Metallic, "
                           "ShadingModel, Wireframe, MeshLod, SceneDepth, MotionVectors, LightComplexity, "
                           "CsmCascades, ScreenOcclusion, ToonRamp, ToonShadow, ToonFaceSdf, PartRole (colors: "
                           "tuning_inspect render visualization_mode description). To keep a mode on, "
                           "tuning_patch render {\"visualization_mode\": ...}. The PNG metadata records the mode",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"output_path", {{"type", "string"}}},
                     {"golden_path", {{"type", "string"}}},
                     {"diff_output_path", {{"type", "string"}}},
                     {"max_rmse", {{"type", "number"}}},
                     {"min_ssim", {{"type", "number"}}},
                     {"include_base64", {{"type", "boolean"}}},
                     {"visualization_mode", {{"type", "string"}}},
                 }},
            },
        }
    );

    const core::Json CapturePathSchema{
        {"type", "object"},
        {"properties", {{"path", {{"type", "string"}}}}},
        {"required", {"path"}},
    };
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "capture_read",
            .Description = "Read the reproduction info inside an engine capture PNG (render_capture or the PrtScr key "
                           "in a window): build commit/config, scene, frame/sim_tick, camera Transform/Camera, "
                           "timeline times, engine and render Tuning (tone_mapper, visualization_mode, ...). path is a "
                           "logical VFS path such as 'captures/<name>.png'",
            .InputSchema = CapturePathSchema,
        }
    );
    core::Json RestoreSchema = CapturePathSchema;
    RestoreSchema["properties"]["load_scene"] = {{"type", "boolean"}};
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "capture_restore",
            .Description =
                "Put the view of an engine capture PNG back: loads its scene (load_scene=false keeps the "
                "loaded one), applies its engine and render Tuning, seeks its timelines to the captured time "
                "(paused) and moves the camera there; then render_capture shows the same view. Live only "
                "(never saved by scene_save). Physics and SpringBone state are not restored, and live "
                "material_patch / unsaved entity edits are only reported in warnings. Check same_commit "
                "and same_config in the reply before comparing pixels",
            .InputSchema = RestoreSchema,
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "log_read",
            .Description =
                "Read the engine's recent log lines (newest kept: 2000). Default: warnings and errors only. Pass "
                "after_sequence = the last_sequence of your previous read to get only new lines; check this "
                "after changing the game or rebuilding, since problems often show only in the log. A line logged "
                "inside a scheduled system also has system (its name) and tick (the simulation tick). contains "
                "filters by text (message, category or system); category keeps one category (the module that "
                "logged: Render, Physics, Game ...). min_levels in the reply is each category's lowest kept level "
                "(log_set_level changes it)",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"after_sequence", {{"type", "integer"}, {"minimum", 0}}},
                     {"min_level", {{"type", "string"}, {"enum", {"debug", "info", "warn", "error", "fatal"}}}},
                     {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 500}}},
                     {"contains", {{"type", "string"}}},
                     {"category", {{"type", "string"}, {"enum", LogCategoryNames}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "log_set_level",
            .Description =
                "Set the lowest log level the engine keeps, for one category (\"Physics\") or, without category, "
                "for all. Lines below it are never made, so log_read cannot show them. Every category starts at "
                "info; use debug on one category while chasing a problem, then set it back to info. "
                "Live only (the person sets start values with --log-level). log_read's min_levels shows the "
                "current levels",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"level", {{"type", "string"}, {"enum", {"debug", "info", "warn", "error", "fatal"}}}},
                     {"category", {{"type", "string"}, {"enum", LogCategoryNames}}},
                 }},
                {"required", {"level"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "perf_inspect",
            .Description = "Capture 8-stage CPU timings, Vulkan GPU timestamp queries, arena memory, "
                           "drawcall stats, long frames and audio output underruns. gpu=false skips the GPU section "
                           "and its device wait (for sampling a live run without stalling it)",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"reset_peaks", {{"type", "boolean"}}},
                     {"gpu", {{"type", "boolean"}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_load",
            .Description = "Load a declarative .scene.json file via VFS and watch for hot-reload. 'path' is a "
                           "logical VFS path such as 'engine://scenes/<name>.scene.json' or "
                           "'game://scenes/<name>.scene.json'",
            .InputSchema = {
                {"type", "object"},
                {"required", {"path"}},
                {"properties", {{"path", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_save",
            .Description = "Save the loaded scene file with the changes made by entity_spawn / entity_patch since it "
                           "was loaded (values as they were set; positions the simulation moved are never saved). "
                           "'path' is a logical VFS path inside a writable mount such as "
                           "'game://scenes/<name>.scene.json'; another path saves a copy. Edits inside a prefab "
                           "instance (entity_patch shows 'prefab_instance') are saved into that prefab file instead, "
                           "and every live instance takes them; 'prefabs' lists the files with their instance counts. "
                           "Save only when the user asks or at the end of a headless batch job",
            .InputSchema = {
                {"type", "object"},
                {"required", {"path"}},
                {"properties", {{"path", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_reload",
            .Description = "Restart the loaded scene: read its .scene.json file from disk again and reset the "
                           "simulation to the file's starting state. Unsaved entity_spawn / entity_patch changes "
                           "are discarded (scene_save first to keep them); live tuning_patch values stay. Fails "
                           "when no scene file is loaded",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "scene_clear",
            .Description = "Clear all entities and switch to an empty scene",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"scene_name", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "tuning_inspect",
            .Description = "Read current tuning parameters of one registered tuning domain, or of every domain ('all', "
                           "the default)",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"domain", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "tuning_patch",
            .Description = "Patch fields of a registered engine or game tuning domain without restart: patch holds "
                           "fields only (tuning_inspect shows them), profile names a non-default profile. Live only: "
                           "nothing writes it back, so edit the tuning JSON file (hot reloaded) to keep a change",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"domain",
                      {{"type", "string"},
                       {"description", "Tuning domain, e.g. render (tone mapper, anti-aliasing, visualization mode)"}}},
                     {"patch",
                      {{"type", "object"}, {"description", R"(Fields to change, e.g. {"tone_mapper": "Aces"})"}}},
                     {"profile",
                      {{"type", "string"}, {"description", "Profile to patch; leave out for the default profile"}}},
                 }},
                {"required", {"domain", "patch"}},
                {"additionalProperties", false},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "debug_draw",
            .Description = "Emit WorldPosition64 debug lines, wire boxes, wire spheres, or axes",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"kind", {{"type", "string"}, {"enum", {"line", "box", "sphere", "axes", "clear"}}}},
                     {"start", WorldPositionSchema},
                     {"end", WorldPositionSchema},
                     {"center", WorldPositionSchema},
                     {"origin", WorldPositionSchema},
                     {"half_extents", WorldPositionSchema},
                     {"radius", {{"type", "number"}}},
                     {"length", {{"type", "number"}}},
                     {"color", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 4}, {"maxItems", 4}}},
                     {"depth_test", {{"type", "boolean"}}},
                     {"duration_frames", {{"type", "integer"}, {"minimum", 0}}},
                 }},
            },
        }
    );

    const core::Json TimelineTarget = {
        {"uuid", {{"type", "string"}}},
        {"name", {{"type", "string"}}},
    };
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "timeline_play",
            .Description = "Play a Timeline (default: the first one) from its current time on the audio clock",
            .InputSchema = {{"type", "object"}, {"properties", TimelineTarget}},
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "timeline_pause",
            .Description = "Pause a Timeline: time and music hold while the simulation keeps running",
            .InputSchema = {{"type", "object"}, {"properties", TimelineTarget}},
        }
    );
    core::Json SeekProperties = TimelineTarget;
    SeekProperties["time_sec"] = {{"type", "number"}, {"minimum", 0}};
    SeekProperties["play"] = {{"type", "boolean"}};
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "timeline_seek",
            .Description = "Seek a Timeline on the next tick (camera cut, SpringBone reset, music moved); "
                           "the same time gives the same state wherever playback was",
            .InputSchema = {
                {"type", "object"},
                {"properties", SeekProperties},
                {"required", {"time_sec"}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "timeline_inspect",
            .Description = "Timeline state: time, duration, audio clock, cut / seek counts, resolved bindings",
            .InputSchema = {{"type", "object"}, {"properties", TimelineTarget}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "engine_quit",
            .Description = "Quit the running engine: its window closes and the process exits after this reply, so "
                           "every later tool call fails until the user starts the engine again. Unsaved "
                           "entity_spawn / entity_patch changes are lost (scene_save first to keep them). Quit "
                           "only when the user asks or at the end of a headless batch job; to restart the scene "
                           "use scene_reload instead",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "engine_rebuild_restart",
            .Description = "After changing C++ code: when your reply ends, the engine quits, rebuilds its "
                           "executables, starts again in the same scene and the conversation continues with a "
                           "message carrying the build result (on a failed build the previous executable starts "
                           "and the message has the compiler errors). Works only from the DevTools AI chat. "
                           "Unsaved scene changes are lost, so ask the user about saving first when there are any",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );

    const core::Json NumberArray{{"type", "array"}, {"items", {{"type", "number"}}}};
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "material_inspect",
            .Description =
                "Material look values in the <model>.cook.json rule vocabulary. target = a cooked model name "
                "(lists every material its meshes use) or a material path <model>/mat_<n>. Each entry "
                "has path, source_name (the glTF material name a cook.json rule matches with \"name\"), "
                "values, and for overridden materials the cooked values plus cook_json_rule",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"target", {{"type", "string"}}}}},
                {"required", {"target"}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "material_patch",
            .Description = "Change a material's look live (seen next frame). fields uses the <model>.cook.json keys: "
                           "shading_model (LitPbr/Unlit/Toon), role (None/Face/Skin/Hair/Eye/Brow/Cloth/Metal), "
                           "outline, see_through, eye_parallax (bool), custom_params [ShadingShift, ShadingToony, "
                           "ShadeLuminance], toon_params [OutlineWidthScale, RimScale, SpecularScale, ShadowScale], "
                           "shade_color [r,g,b], outline_color [r,g,b,blend]; shorter arrays keep the rest. Live "
                           "only: lasts until material_reset or quit. To keep it, add the returned cook_json_rule "
                           "to the materials list of the model's .cook.json (after rules it must win over) and "
                           "recook",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"path", {{"type", "string"}}},
                     {"fields",
                      {
                          {"type", "object"},
                          {"properties",
                           {
                               {"shading_model", {{"type", "string"}, {"enum", {"LitPbr", "Unlit", "Toon"}}}},
                               {"role",
                                {{"type", "string"},
                                 {"enum", {"None", "Face", "Skin", "Hair", "Eye", "Brow", "Cloth", "Metal"}}}},
                               {"outline", {{"type", "boolean"}}},
                               {"see_through", {{"type", "boolean"}}},
                               {"eye_parallax", {{"type", "boolean"}}},
                               {"custom_params", NumberArray},
                               {"toon_params", NumberArray},
                               {"shade_color", NumberArray},
                               {"outline_color", NumberArray},
                           }},
                          {"additionalProperties", false},
                      }},
                 }},
                {"required", {"path", "fields"}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "material_reset",
            .Description = "Drop live material_patch overrides: one material (path) or all (no path); the cooked "
                           "values show again",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"path", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "replay_save",
            .Description = "Save the input the engine recorded since the scene last started (load, reload or replay; "
                           "up to an hour) as a .replay.json file, with the start state (scene with its unsaved "
                           "changes, tuning) and the current simulation state hash as the expected end. Use it when "
                           "the person says something just looked wrong, then replay_play it to see it again. "
                           "'path' is a logical path ending in .replay.json (default "
                           "captures/replays/replay_<time>.replay.json)",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"path", {{"type", "string"}}}}},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "replay_play",
            .Description = "Replay a .replay.json file: restore its start state (like scene_reload, unsaved scene "
                           "changes are dropped) and feed its recorded input tick by tick instead of live input. "
                           "watch_last_sec: run everything before the last N seconds fast and play those at the play "
                           "speed (default: play all). run_to_end: run the whole replay inside this call (no "
                           "watching) and return the result. At the end the simulation pauses on the last recorded "
                           "tick; replay_inspect says whether the state matches the recording (same build and "
                           "platform only)",
            .InputSchema = {
                {"type", "object"},
                {"required", {"path"}},
                {"properties",
                 {
                     {"path", {{"type", "string"}}},
                     {"watch_last_sec", {{"type", "number"}, {"minimum", 0.0}}},
                     {"run_to_end", {{"type", "boolean"}}},
                 }},
            },
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Query,
            .Name = "replay_inspect",
            .Description = "Replay progress and result (phase idle / playing / finished / stopped, tick, matches "
                           "with expected and actual state hash) and what is being recorded now (start tick, ticks, "
                           "changes a replay would not repeat)",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .Kind = AgentToolKind::Control,
            .Name = "replay_stop",
            .Description = "Stop a running replay; live input drives the game again from the current state",
            .InputSchema = {{"type", "object"}, {"properties", core::Json::MakeObject()}},
        }
    );

    for (AgentToolSpecification& Tool : Tools) {
        switch (Tool.Kind) {
            case AgentToolKind::Query:
                Tool.Description += ". [query: reads only]";
                break;
            case AgentToolKind::Edit:
                Tool.Description += ". [edit: recorded for scene_save]";
                break;
            case AgentToolKind::Control:
                Tool.Description += ". [control: drives the running engine; scene_save never keeps it]";
                break;
        }
    }
    for (AgentToolSpecification& Tool : Tools) {
        CloseObjectSchemas(Tool.InputSchema);
    }
    return Tools;
}

}  // namespace

std::vector<AgentToolSpecification> AgentDispatcher::BuildToolCatalog() const {
    return BuildToolCatalogForWorld(TargetRuntime.GetWorld());
}

const AgentToolSpecification* AgentDispatcher::FindTool(std::string_view Name) {
    // Game modules register components at startup, so the catalog (whose component schemas follow the registry) is
    // rebuilt only when the number of registered components changes.
    const usize ComponentCount = TargetRuntime.GetWorld().GetRegisteredComponents().size();
    if (CachedToolCatalog.empty() || CachedToolCatalogComponentCount != ComponentCount) {
        CachedToolCatalog = BuildToolCatalog();
        CachedToolCatalogComponentCount = ComponentCount;
    }
    const auto It = std::ranges::find(CachedToolCatalog, Name, &AgentToolSpecification::Name);
    return It == CachedToolCatalog.end() ? nullptr : &*It;
}

std::vector<AgentToolSpecification> AgentDispatcher::BuildDefaultToolCatalog() {
    world::World DefaultWorld;
    runtime::Runtime::RegisterEngineComponents(DefaultWorld);
    return BuildToolCatalogForWorld(DefaultWorld);
}

core::Json AgentDispatcher::Inspect() const {
    return core::Json{
        {"subsystem", "plana::agent::AgentDispatcher"},
        {"requests_handled", RequestsHandled},
        {"errors_returned", ErrorsReturned},
        {"quit_requested", QuitRequested},
    };
}

}  // namespace plana::agent
