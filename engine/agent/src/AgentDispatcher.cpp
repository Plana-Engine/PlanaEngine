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
#include "plana/anim/AnimationSystem.h"
#include "plana/core/AsciiText.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Types.h"
#include "plana/gameplay/CameraRigSystem.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileWatcher.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/GoldenImage.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/EngineTuningStore.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

nlohmann::json MakeErrorResponse(const nlohmann::json& Id, i32 Code, std::string_view Message) {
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

nlohmann::json MakeSuccessResponse(const nlohmann::json& Id, nlohmann::json Result) {
    return nlohmann::json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"result", std::move(Result)},
    };
}

// MCP tool names are the RPC method with its first '.' written as '_' ("entity_spawn" -> "entity.spawn",
// "sim_set_speed" -> "sim.set_speed"); a name that already has a '.' is an RPC method.
std::string NormalizeMethodName(std::string_view Name) {
    std::string Canonical(Name);
    if (Canonical.find('.') == std::string::npos) {
        const usize Underscore = Canonical.find('_');
        if (Underscore != std::string::npos) {
            Canonical[Underscore] = '.';
        }
    }
    return Canonical;
}

// Tells the undo journal what an entity.patch is about to change (after validation, before any mutation).
void RecordPatchForUndo(
    AgentUndoJournal& Journal,
    const world::World& SourceWorld,
    world::EntityId Target,
    bool ChangesNameOrTag,
    const nlohmann::json* ComponentPatch,
    const std::vector<std::string>& RemoveNames,
    bool HasLookAt
) {
    if (ChangesNameOrTag) {
        Journal.BeforeNameAndTag(SourceWorld, Target);
    }
    if (ComponentPatch != nullptr) {
        for (const auto& [ComponentName, ComponentPayload] : ComponentPatch->items()) {
            std::vector<std::string> Fields;
            if (ComponentPayload.is_object()) {
                for (const auto& [FieldKey, FieldValue] : ComponentPayload.items()) {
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
    const nlohmann::json& Object,
    std::string_view Key,
    std::string_view Default,
    std::string& OutValue,
    std::string& OutError
) {
    const auto It = Object.find(Key);
    if (It == Object.end() || It->is_null()) {
        OutValue.assign(Default);
        return true;
    }
    if (!It->is_string()) {
        OutError = std::format("'{}' must be a string", Key);
        return false;
    }
    OutValue = It->get<std::string>();
    return true;
}

bool ReadOptionalBool(
    const nlohmann::json& Object,
    std::string_view Key,
    bool Default,
    bool& OutValue,
    std::string& OutError
) {
    const auto It = Object.find(Key);
    if (It == Object.end() || It->is_null()) {
        OutValue = Default;
        return true;
    }
    if (!It->is_boolean()) {
        OutError = std::format("'{}' must be a boolean", Key);
        return false;
    }
    OutValue = It->get<bool>();
    return true;
}

bool ReadOptionalU64(
    const nlohmann::json& Object,
    std::string_view Key,
    u64 Default,
    u64& OutValue,
    std::string& OutError
) {
    const auto It = Object.find(Key);
    if (It == Object.end() || It->is_null()) {
        OutValue = Default;
        return true;
    }
    if (It->is_number_unsigned()) {
        OutValue = It->get<u64>();
        return true;
    }
    if (It->is_number_integer()) {
        const i64 Raw = It->get<i64>();
        if (Raw >= 0) {
            OutValue = static_cast<u64>(Raw);
            return true;
        }
    }
    OutError = std::format("'{}' must be a non-negative integer", Key);
    return false;
}

bool ReadOptionalU32(
    const nlohmann::json& Object,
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
    const nlohmann::json& Object,
    std::string_view Key,
    f32 Default,
    f32& OutValue,
    std::string& OutError
) {
    const auto It = Object.find(Key);
    if (It == Object.end() || It->is_null()) {
        OutValue = Default;
        return true;
    }
    if (!It->is_number()) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    const f32 Candidate = It->get<f32>();
    if (!std::isfinite(Candidate)) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    OutValue = Candidate;
    return true;
}

bool ReadOptionalF64(
    const nlohmann::json& Object,
    std::string_view Key,
    f64 Default,
    f64& OutValue,
    std::string& OutError
) {
    const auto It = Object.find(Key);
    if (It == Object.end() || It->is_null()) {
        OutValue = Default;
        return true;
    }
    if (!It->is_number()) {
        OutError = std::format("'{}' must be a finite number", Key);
        return false;
    }
    const f64 Candidate = It->get<f64>();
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
    const nlohmann::json* ComponentsJson,
    bool HasLookAt,
    std::string& OutError
) {
    const nlohmann::json* ChildOfJson = nullptr;
    if (ComponentsJson != nullptr && ComponentsJson->is_object() && ComponentsJson->contains("ChildOf") &&
        (*ComponentsJson)["ChildOf"].is_object()) {
        ChildOfJson = &(*ComponentsJson)["ChildOf"];
    }
    core::Uuid ParentId{};
    if (ChildOfJson != nullptr && ChildOfJson->contains("parent")) {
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
    if (RootOnly.empty() && ComponentsJson != nullptr && ComponentsJson->is_object()) {
        for (const auto& [ComponentName, Payload] : ComponentsJson->items()) {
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
    const nlohmann::json& Params,
    world::EntityId& OutEntity,
    std::string& OutError
) {
    if (Params.contains("uuid") && !Params["uuid"].is_null()) {
        if (!Params["uuid"].is_string()) {
            OutError = "'uuid' must be a string";
            return false;
        }
        core::Uuid ParsedUuid{};
        if (!core::Uuid::TryParse(Params["uuid"].get_ref<const std::string&>(), ParsedUuid)) {
            OutError = "invalid 'uuid' format";
            return false;
        }
        OutEntity = TargetWorld.FindEntityByUuid(ParsedUuid);
        if (!OutEntity.IsValid()) {
            OutError = std::format("no alive entity found for uuid '{}'", Params["uuid"].get<std::string>());
            return false;
        }
        return true;
    }

    if (Params.contains("name") && !Params["name"].is_null()) {
        if (!Params["name"].is_string()) {
            OutError = "'name' must be a string";
            return false;
        }
        const auto& TargetName = Params["name"].get_ref<const std::string&>();
        OutEntity = TargetWorld.FindEntityByName(TargetName);
        if (!OutEntity.IsValid()) {
            OutError = std::format("no alive entity found with name '{}'", TargetName);
            return false;
        }
        // Names are not unique: refuse to guess between several entities with the same name.
        std::vector<std::string> SameName;
        TargetWorld.EachDeterministic<world::NameComponent>([&](world::EntityId Entity,
                                                                const world::NameComponent& Name) {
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

// render.capture `visualization_mode`: switches the engine Tuning mode for one capture and puts the previous mode
// back when the capture is done (also on failure), so the capture is live-only like the rest of render.capture.
class ScopedVisualizationMode final {
public:
    explicit ScopedVisualizationMode(world::EngineTuningStore& InTuning)
        : Tuning(InTuning) {}
    ScopedVisualizationMode(const ScopedVisualizationMode&) = delete;
    ScopedVisualizationMode& operator=(const ScopedVisualizationMode&) = delete;
    ~ScopedVisualizationMode() {
        if (Active && Tuning.GetEngineParams().VisualizationMode != Previous) {
            Tuning.EditEngineParams([this](world::EngineTuningParams& Params) {
                Params.VisualizationMode = Previous;
            });
        }
    }

    // Applies Params["visualization_mode"] when present; false (with OutError naming the modes) for an unknown one.
    [[nodiscard]] bool Apply(const nlohmann::json& Params, std::string& OutError) {
        if (!Params.contains("visualization_mode")) {
            return true;
        }
        const world::TuningVisualizationMode Before = Tuning.GetEngineParams().VisualizationMode;
        std::string PatchError;
        if (!Tuning.PatchFromJson(nlohmann::json{{"visualization_mode", Params["visualization_mode"]}}, PatchError)) {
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
                world::EngineTuningParams::DescribeType().FindField("visualization_mode")) {
            for (const core::EnumEntry& Option : Field->EnumOptions) {
                Names += Names.empty() ? Option.Name : ", " + Option.Name;
            }
        }
        return Names;
    }

    world::EngineTuningStore& Tuning;
    world::TuningVisualizationMode Previous = world::TuningVisualizationMode::Lit;
    bool Active = false;
};

}  // namespace

AgentDispatcher::AgentDispatcher(runtime::Runtime& InRuntime) noexcept
    : TargetRuntime(InRuntime) {}

nlohmann::json AgentDispatcher::ExecuteRequest(const nlohmann::json& Request) {
    if (!Request.is_object()) {
        ++ErrorsReturned;
        return MakeErrorResponse(nullptr, RpcInvalidRequest, "Request must be a JSON object");
    }

    const bool HasId = Request.contains("id");
    const nlohmann::json IdValue = HasId ? Request["id"] : nlohmann::json(nullptr);

    if (!Request.contains("method") || !Request["method"].is_string()) {
        ++ErrorsReturned;
        return MakeErrorResponse(IdValue, RpcInvalidRequest, "Missing or non-string 'method' field");
    }

    nlohmann::json Params = nlohmann::json::object();
    if (Request.contains("params") && !Request["params"].is_null()) {
        if (!Request["params"].is_object()) {
            ++ErrorsReturned;
            return MakeErrorResponse(IdValue, RpcInvalidParams, "'params' must be a JSON object");
        }
        Params = Request["params"];
    }

    ++RequestsHandled;
    nlohmann::json Result;
    i32 ErrorCode = 0;
    std::string ErrorMessage;
    bool Ok = false;
    try {
        Ok = InvokeMethod(Request["method"].get_ref<const std::string&>(), Params, Result, ErrorCode, ErrorMessage);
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
        return nlohmann::json{};
    }

    if (!Ok) {
        ++ErrorsReturned;
        return MakeErrorResponse(IdValue, ErrorCode, ErrorMessage);
    }
    return MakeSuccessResponse(IdValue, std::move(Result));
}

std::string AgentDispatcher::ExecuteRequestText(std::string_view RawJsonText) {
    const nlohmann::json Parsed = nlohmann::json::parse(RawJsonText, nullptr, false);
    if (Parsed.is_discarded()) {
        ++ErrorsReturned;
        return core::ToCompactJsonText(MakeErrorResponse(nullptr, RpcParseError, "Invalid JSON payload"));
    }

    if (Parsed.is_array()) {
        if (Parsed.empty()) {
            ++ErrorsReturned;
            return core::ToCompactJsonText(MakeErrorResponse(nullptr, RpcInvalidRequest, "Empty JSON-RPC batch"));
        }
        nlohmann::json BatchOut = nlohmann::json::array();
        for (const nlohmann::json& Item : Parsed) {
            nlohmann::json Response = ExecuteRequest(Item);
            if (!Response.is_null()) {
                BatchOut.push_back(std::move(Response));
            }
        }
        return BatchOut.empty() ? std::string{} : core::ToCompactJsonText(BatchOut);
    }

    const nlohmann::json Response = ExecuteRequest(Parsed);
    return Response.is_null() ? std::string{} : core::ToCompactJsonText(Response);
}

bool AgentDispatcher::InvokeMethod(
    std::string_view Method,
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    i32& OutErrorCode,
    std::string& OutErrorMessage
) {
    const std::string Canonical = NormalizeMethodName(Method);
    OutErrorCode = RpcInvalidParams;
    // Every handler reads Params as an object; ExecuteRequest and the MCP bridge pass {} when params are absent.
    if (!Params.is_object()) {
        OutErrorMessage = std::format("{} params must be a JSON object", Canonical);
        return false;
    }
    const AgentToolSpecification* Tool = FindTool(Canonical);
    if (Tool == nullptr) {
        OutErrorCode = RpcMethodNotFound;
        OutErrorMessage = std::format("Unknown RPC method '{}'", Method);
        return false;
    }
    if (!CheckJsonAgainstSchema(Params, Tool->InputSchema, "params", OutErrorMessage)) {
        OutErrorMessage = std::format("{}: {}", Canonical, OutErrorMessage);
        return false;
    }

    if (Canonical == "world.query") {
        return HandleWorldQuery(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "subsystem.inspect") {
        return HandleSubsystemInspect(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "entity.spawn") {
        return HandleEntitySpawn(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "prefab.spawn") {
        return HandlePrefabSpawn(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "prefab.create") {
        return HandlePrefabCreate(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "prefab.thumbnail") {
        return HandlePrefabThumbnail(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "entity.patch") {
        return HandleEntityPatch(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "sim.step") {
        return HandleSimStep(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "world.send_request") {
        return HandleWorldSendRequest(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "sim.set_speed") {
        return HandleSimSetSpeed(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "log.read") {
        return HandleLogRead(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "log.set_level") {
        return HandleLogSetLevel(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "render.capture") {
        const bool Ok = HandleRenderCapture(Params, OutResult, OutErrorMessage);
        if (!Ok) {
            OutErrorCode = RpcExecutionError;
        }
        return Ok;
    }
    if (Canonical == "capture.read") {
        return HandleCaptureRead(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "capture.restore") {
        const bool Ok = HandleCaptureRestore(Params, OutResult, OutErrorMessage);
        if (Ok && UndoJournal != nullptr && OutResult.value("scene_loaded", false)) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Canonical == "perf.snapshot") {
        return HandlePerformanceSnapshot(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "scene.load" || Canonical == "scene.reload" || Canonical == "scene.clear") {
        const bool Ok = (Canonical == "scene.load") ? HandleSceneLoad(Params, OutResult, OutErrorMessage)
            : (Canonical == "scene.reload")         ? HandleSceneReload(Params, OutResult, OutErrorMessage)
                                                    : HandleSceneClear(Params, OutResult, OutErrorMessage);
        if (Ok && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Canonical == "scene.save") {
        return HandleSceneSave(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "replay.save" || Canonical == "replay.play" || Canonical == "replay.status" ||
        Canonical == "replay.stop") {
        const bool Ok = HandleReplay(std::string_view{Canonical}.substr(7), Params, OutResult, OutErrorMessage);
        if (Ok && Canonical == "replay.play" && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Canonical == "tuning.get") {
        return HandleTuningGet(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "tuning.patch") {
        return HandleTuningPatch(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "debug.draw") {
        return HandleDebugDraw(Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "material.get" || Canonical == "material.patch" || Canonical == "material.reset") {
        return HandleMaterial(std::string_view{Canonical}.substr(9), Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "timeline.play" || Canonical == "timeline.pause" || Canonical == "timeline.seek" ||
        Canonical == "timeline.inspect") {
        return HandleTimeline(std::string_view{Canonical}.substr(9), Params, OutResult, OutErrorMessage);
    }
    if (Canonical == "engine.quit") {
        QuitRequested = true;
        TargetRuntime.GetPlatform().RequestQuit();
        PLANA_LOG_INFO(Agent, "Received engine.quit request");
        OutResult = nlohmann::json{{"quitting", true}};
        return true;
    }

    if (Canonical == "engine.rebuild_restart") {
        if (!TargetRuntime.IsRebuildRestartAvailable()) {
            OutErrorCode = RpcExecutionError;
            OutErrorMessage =
                "engine.rebuild_restart works only from the DevTools AI chat; ask the user to rebuild "
                "and restart the engine";
            return false;
        }
        TargetRuntime.RequestRebuildRestart();
        PLANA_LOG_INFO(Agent, "Received engine.rebuild_restart request");
        OutResult = nlohmann::json{
            {"restart_scheduled", true},
            {"next",
             "End your reply now. When it ends the engine quits, rebuilds, starts again in the same scene and "
             "sends you a message with the build result."},
        };
        return true;
    }

    OutErrorCode = RpcMethodNotFound;
    OutErrorMessage = std::format("Unknown RPC method '{}'", Method);
    return false;
}

bool AgentDispatcher::HandleWorldQuery(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
    const world::World& WorldRef = TargetRuntime.GetWorld();

    std::vector<std::string> WithComponents;
    std::vector<std::string> WithoutComponents;
    if (Params.contains("with_components")) {
        if (!Params["with_components"].is_array()) {
            OutError = "'with_components' must be an array of component names";
            return false;
        }
        for (const auto& Entry : Params["with_components"]) {
            if (!Entry.is_string()) {
                OutError = "'with_components' entries must be strings";
                return false;
            }
            WithComponents.push_back(Entry.get<std::string>());
        }
    }
    if (Params.contains("without_components")) {
        if (!Params["without_components"].is_array()) {
            OutError = "'without_components' must be an array of component names";
            return false;
        }
        for (const auto& Entry : Params["without_components"]) {
            if (!Entry.is_string()) {
                OutError = "'without_components' entries must be strings";
                return false;
            }
            WithoutComponents.push_back(Entry.get<std::string>());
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
    nlohmann::json MatchedEntities = nlohmann::json::array();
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

        if (MatchIndex >= Offset && MatchedEntities.size() < Limit) {
            if (IncludeComponents) {
                MatchedEntities.push_back(WorldRef.SerializeEntity(Entity, core::FieldFlags::Inspectable));
            } else {
                MatchedEntities.push_back({
                    {"uuid", WorldRef.GetUuid(Entity).ToString()},
                    {"name", EntityName},
                    {"tag", EntityTag},
                });
            }
        }
        ++MatchIndex;
    }

    OutResult = nlohmann::json{
        {"scene_name", WorldRef.GetSceneName()},
        {"total_alive", AllAlive.size()},
        {"matched_count", MatchIndex},
        {"entities", std::move(MatchedEntities)},
    };

    if (IncludeSchemas) {
        nlohmann::json Schemas = nlohmann::json::object();
        for (const core::TypeDescriptor* Description : WorldRef.GetRegisteredComponents()) {
            Schemas[Description->Name] = Description->BuildJsonSchema();
        }
        OutResult["component_schemas"] = std::move(Schemas);
        nlohmann::json RequestSchemas = nlohmann::json::object();
        for (const core::TypeDescriptor* Description : WorldRef.GetRequestTypes()) {
            RequestSchemas[Description->Name] = Description->BuildJsonSchema();
        }
        OutResult["request_schemas"] = std::move(RequestSchemas);
    }

    return true;
}

bool AgentDispatcher::HandleSubsystemInspect(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    std::string Target = "all";
    if (Params.contains("subsystem") && !Params["subsystem"].is_null()) {
        if (!ReadOptionalString(Params, "subsystem", "all", Target, OutError)) {
            return false;
        }
    }

    const bool HasEntityTarget = (Params.contains("uuid") && !Params["uuid"].is_null()) ||
        (Params.contains("name") && !Params["name"].is_null());

    if (HasEntityTarget) {
        world::World& WorldRef = TargetRuntime.GetWorld();
        world::EntityId TargetEntity{};
        if (!ResolveTargetEntity(WorldRef, Params, TargetEntity, OutError)) {
            return false;
        }
        if (Target == "all" || Target == "runtime") {
            const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(TargetEntity);
            OutResult = nlohmann::json{
                {"uuid", WorldRef.GetUuid(TargetEntity).ToString()},
                {"name", (NameEntry != nullptr) ? NameEntry->Name : std::string{}},
                {"world", WorldRef.SerializeEntity(TargetEntity, core::FieldFlags::Inspectable)},
                {"physics", TargetRuntime.GetPhysics().InspectEntity(WorldRef, TargetEntity)},
                {"anim", TargetRuntime.GetAnimation().InspectEntity(WorldRef, TargetEntity)},
            };
            return true;
        }
        if (Target == "world") {
            OutResult = WorldRef.SerializeEntity(TargetEntity, core::FieldFlags::Inspectable);
            return true;
        }
        if (Target == "physics" || Target == "physics_world") {
            OutResult = TargetRuntime.GetPhysics().InspectEntity(WorldRef, TargetEntity);
            return true;
        }
        if (Target == "anim" || Target == "animation") {
            OutResult = TargetRuntime.GetAnimation().InspectEntity(WorldRef, TargetEntity);
            return true;
        }
        OutError = std::format(
            "subsystem '{}' does not support per-entity inspection (use 'all', 'world', 'physics', or 'anim')",
            Target
        );
        return false;
    }

    if (Target == "all" || Target == "runtime") {
        OutResult = TargetRuntime.Inspect();
        OutResult["agent_dispatcher"] = Inspect();
        return true;
    }
    if (Target == "world") {
        OutResult = TargetRuntime.GetWorld().Inspect();
        return true;
    }
    if (Target == "render" || Target == "renderer") {
        if (TargetRuntime.GetRenderer() == nullptr) {
            OutResult = {{"subsystem", "plana::render::Renderer"}, {"initialized", false}};
        } else {
            OutResult = TargetRuntime.GetRenderer()->Inspect();
        }
        return true;
    }
    if (Target == "rhi") {
        if (TargetRuntime.GetRenderer() == nullptr) {
            OutResult = {{"subsystem", "plana::rhi::Device"}, {"initialized", false}};
        } else {
            OutResult = TargetRuntime.GetRenderer()->GetDevice().Inspect();
        }
        return true;
    }
    if (Target == "platform") {
        OutResult = TargetRuntime.GetPlatform().Inspect();
        return true;
    }
    if (Target == "jobs" || Target == "job_system") {
        OutResult = TargetRuntime.GetJobSystem().Inspect();
        return true;
    }
    if (Target == "vfs") {
        OutResult = TargetRuntime.GetVfs().Inspect();
        return true;
    }
    if (Target == "watcher" || Target == "file_watcher") {
        OutResult = TargetRuntime.GetFileWatcher().Inspect();
        return true;
    }
    if (Target == "tuning") {
        OutResult = TargetRuntime.GetEngineTuning().Inspect();
        return true;
    }
    if (Target == "asset" || Target == "assets" || Target == "asset_manager") {
        OutResult = TargetRuntime.GetAssetManager().Inspect();
        return true;
    }
    if (Target == "physics" || Target == "physics_world") {
        OutResult = TargetRuntime.GetPhysics().Inspect();
        return true;
    }
    if (Target == "anim" || Target == "animation") {
        OutResult = TargetRuntime.GetAnimation().Inspect();
        return true;
    }
    if (Target == "audio") {
        OutResult = TargetRuntime.InspectAudio();
        return true;
    }
    if (Target == "input" || Target == "input_actions") {
        OutResult = TargetRuntime.GetInputActions().Inspect();
        return true;
    }
    if (Target == "game" || Target == "game_module") {
        OutResult = TargetRuntime.InspectGameModule();
        return true;
    }
    if (Target == "camera_rig") {
        OutResult = TargetRuntime.GetCameraRig().Inspect();
        return true;
    }
    if (Target == "agent") {
        OutResult = Inspect();
        return true;
    }

    OutError = std::format("unknown subsystem '{}'", Target);
    return false;
}

bool AgentDispatcher::HandleEntitySpawn(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();

    core::Uuid ExplicitUuid{};
    if (Params.contains("uuid") && !Params["uuid"].is_null()) {
        if (!Params["uuid"].is_string() ||
            !core::Uuid::TryParse(Params["uuid"].get_ref<const std::string&>(), ExplicitUuid) ||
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

    // spawn only creates: changing an existing entity is entity.patch, which records just the changed fields.
    if (ExplicitUuid.IsValid() && WorldRef.FindEntityByUuid(ExplicitUuid).IsValid()) {
        OutError = std::format(
            "an entity with uuid {} already exists; use entity.patch to change it",
            ExplicitUuid.ToString()
        );
        return false;
    }

    // Phase 1: Validate components and look_at BEFORE creating or mutating any entity.
    if (Params.contains("components") && !Params["components"].is_null()) {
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
    if (Params.contains("look_at") && !Params["look_at"].is_null()) {
        std::string CoordinateError;
        if (!core::FieldCodec<core::WorldPosition64>::FromJson(Params["look_at"], TargetPosition, CoordinateError)) {
            OutError = std::format("look_at: {}", CoordinateError);
            return false;
        }
        HasLookAt = true;
    }

    const nlohmann::json* SpawnComponents =
        (Params.contains("components") && !Params["components"].is_null()) ? &Params["components"] : nullptr;
    if (!ValidateTransformParenting(WorldRef, world::EntityId{}, SpawnComponents, HasLookAt, OutError)) {
        return false;
    }

    // Phase 2: Commit validated entity creation and component state. An entity made by editing gets a random Uuid
    // (not the game's seeded sequence), so scenes edited in different sessions never share Uuids.
    const core::Uuid SpawnUuid = ExplicitUuid.IsValid() ? ExplicitUuid : core::Uuid::NewRandom();
    const world::EntityId Created = WorldRef.SpawnWithUuid(Name, SpawnUuid);
    if (!Created.IsValid()) {
        OutError =
            std::format("an entity with uuid {} already exists; use entity.patch to change it", SpawnUuid.ToString());
        return false;
    }

    if (!Name.empty() || !Tag.empty()) {
        auto& NameEntry = WorldRef.AddOrReplace<world::NameComponent>(Created);
        NameEntry.Name = Name;
        NameEntry.Tag = Tag;
    }

    if (Params.contains("components") && !Params["components"].is_null()) {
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

bool AgentDispatcher::HandleEntityPatch(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    world::EntityId Target{};
    if (!ResolveTargetEntity(WorldRef, Params, Target, OutError)) {
        return false;
    }

    bool ShouldDestroy = false;
    if (!ReadOptionalBool(Params, "destroy", false, ShouldDestroy, OutError)) {
        return false;
    }
    if (ShouldDestroy) {
        const std::string DeletedUuid = WorldRef.GetUuid(Target).ToString();
        // Children go with their parent (World::Despawn), so each one is journaled and saved as destroyed too.
        nlohmann::json DestroyedUuids = nlohmann::json::array();
        for (const world::EntityId Member : WorldRef.CollectWithDescendants(Target)) {
            if (UndoJournal != nullptr) {
                UndoJournal->BeforeEntityDestroyed(WorldRef, Member);
            }
            TargetRuntime.GetSceneEdits().RecordDestroyed(WorldRef.GetUuid(Member));
            DestroyedUuids.push_back(WorldRef.GetUuid(Member).ToString());
        }
        (void)WorldRef.Despawn(Target);
        OutResult = nlohmann::json{
            {"destroyed", true},
            {"uuid", DeletedUuid},
            {"destroyed_uuids", std::move(DestroyedUuids)},
        };
        return true;
    }

    // Phase 1: Validate all patch fields BEFORE mutating Target (transactional patch).
    const bool HasSetName = Params.contains("set_name") && !Params["set_name"].is_null();
    const bool HasSetTag = Params.contains("set_tag") && !Params["set_tag"].is_null();
    std::string NewName;
    std::string NewTag;
    if (HasSetName && !ReadOptionalString(Params, "set_name", {}, NewName, OutError)) {
        return false;
    }
    if (HasSetTag && !ReadOptionalString(Params, "set_tag", {}, NewTag, OutError)) {
        return false;
    }

    const nlohmann::json* ComponentPatch = nullptr;
    if (Params.contains("components") && !Params["components"].is_null()) {
        ComponentPatch = &Params["components"];
    } else if (Params.contains("set_components") && !Params["set_components"].is_null()) {
        ComponentPatch = &Params["set_components"];
    }
    if (ComponentPatch != nullptr &&
        !WorldRef.ValidateEntityComponentsJson(Target, *ComponentPatch, OutError, core::FieldFlags::LiveTunable)) {
        return false;
    }

    std::vector<std::string> RemoveNames;
    if (Params.contains("remove_components") && !Params["remove_components"].is_null()) {
        if (!Params["remove_components"].is_array()) {
            OutError = "'remove_components' must be a string array";
            return false;
        }
        for (const auto& Item : Params["remove_components"]) {
            if (!Item.is_string()) {
                OutError = "'remove_components' items must be strings";
                return false;
            }
            const std::string ComponentName = Item.get<std::string>();
            if (WorldRef.FindPoolByName(ComponentName) == nullptr) {
                OutError = std::format("unknown component type '{}'", ComponentName);
                return false;
            }
            RemoveNames.push_back(ComponentName);
        }
    }

    bool HasLookAt = false;
    core::WorldPosition64 TargetPosition{};
    if (Params.contains("look_at") && !Params["look_at"].is_null()) {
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

    // Each applied change is recorded right away (values as set, before any tick) for scene.save.
    world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    const core::Uuid TargetUuid = WorldRef.GetUuid(Target);
    if (HasSetName || HasSetTag) {
        SceneEdits.RecordNameAndTag(WorldRef, Target);
    }

    if (ComponentPatch != nullptr) {
        if (!WorldRef.ApplyEntityComponentsJson(Target, *ComponentPatch, OutError, core::FieldFlags::LiveTunable)) {
            return false;
        }
        for (const auto& [ComponentName, ComponentPayload] : ComponentPatch->items()) {
            std::vector<std::string> Fields;
            if (ComponentPayload.is_object()) {
                for (const auto& [FieldKey, FieldValue] : ComponentPayload.items()) {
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
    if (HasLookAt || (ComponentPatch != nullptr && ComponentPatch->contains("Transform"))) {
        physics::FollowEditedTransform(WorldRef, Target);
    }

    WorldRef.SyncTransforms();
    OutResult = WorldRef.SerializeEntity(Target, core::FieldFlags::Inspectable);
    if (world::PrefabInstanceInfo Instance; world::FindPrefabInstanceOf(WorldRef, Target, Instance)) {
        // Shown before saving: scene.save writes this edit into the prefab, which every live instance then takes.
        OutResult["prefab_instance"] = nlohmann::json{
            {"root_uuid", WorldRef.GetUuid(Instance.Root).ToString()},
            {"prefab", Instance.Prefab.GetPath()},
            {"live_instances", Instance.LiveInstanceCount},
        };
    }
    return true;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool AgentDispatcher::HandleSimStep(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
    u64 Frames = 1;
    if (!ReadOptionalU64(Params, "frames", 1, Frames, OutError)) {
        return false;
    }
    if (Frames > 100000ULL) {
        OutError = "'frames' exceeds single-call safety cap (100000)";
        return false;
    }

    // Validate 'observe' before stepping: the step itself cannot be rolled back.
    const nlohmann::json* Observe = nullptr;
    if (Params.contains("observe") && !Params["observe"].is_null()) {
        if (!ValidateObserveSpecification(Params["observe"], OutError)) {
            return false;
        }
        Observe = &Params["observe"];
    }

    const platform::InputActionMap& Actions = TargetRuntime.GetInputActions();
    nlohmann::json ActionContexts = nlohmann::json::object();
    nlohmann::json AxisContexts = nlohmann::json::object();

    std::vector<platform::InputFrame> StagedInputs;
    if (Params.contains("inputs") && !Params["inputs"].is_null()) {
        if (!Params["inputs"].is_array()) {
            OutError = "'inputs' must be an array of InputFrame objects";
            return false;
        }
        StagedInputs.reserve(Params["inputs"].size());
        for (const nlohmann::json& InObject : Params["inputs"]) {
            if (!InObject.is_object()) {
                OutError = "each entry in 'inputs' must be an object";
                return false;
            }
            platform::InputFrame Frame{};
            if (InObject.contains("move_axis") && !InObject["move_axis"].is_null()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["move_axis"], Frame.MoveAxis, Error)) {
                    OutError = std::format("inputs.move_axis: {}", Error);
                    return false;
                }
            }
            if (InObject.contains("look_delta") && !InObject["look_delta"].is_null()) {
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
                InObject.contains("has_gamepad_analog") && !InObject["has_gamepad_analog"].is_null();
            if (!ExplicitGamepadFlag &&
                ((InObject.contains("raw_left_trigger") && !InObject["raw_left_trigger"].is_null()) ||
                 (InObject.contains("raw_right_trigger") && !InObject["raw_right_trigger"].is_null()))) {
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.contains("raw_left_stick") && !InObject["raw_left_stick"].is_null()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["raw_left_stick"], Frame.RawLeftStick, Error)) {
                    OutError = std::format("inputs.raw_left_stick: {}", Error);
                    return false;
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.contains("raw_right_stick") && !InObject["raw_right_stick"].is_null()) {
                std::string Error;
                if (!core::FieldCodec<core::Vec2>::FromJson(InObject["raw_right_stick"], Frame.RawRightStick, Error)) {
                    OutError = std::format("inputs.raw_right_stick: {}", Error);
                    return false;
                }
                Frame.HasGamepadAnalog = true;
            }
            if (InObject.contains("keys") && !InObject["keys"].is_null()) {
                if (!InObject["keys"].is_array()) {
                    OutError = "'inputs.keys' must be an array of KeyCode names";
                    return false;
                }
                for (const auto& KeyName : InObject["keys"]) {
                    // The tool schema already refuses non-string entries.
                    const std::optional<platform::KeyCode> Key =
                        core::EnumFromName<platform::KeyCode>(KeyName.get_ref<const std::string&>());
                    if (!Key) {
                        OutError = "unknown KeyCode name in 'inputs.keys'";
                        return false;
                    }
                    Frame.SetKeyDown(*Key, true);
                }
            }
            if (InObject.contains("actions") && !InObject["actions"].is_null()) {
                if (!InObject["actions"].is_array()) {
                    OutError = "'inputs.actions' must be an array of input action names";
                    return false;
                }
                for (const auto& ActionName : InObject["actions"]) {
                    if (!ActionName.is_string()) {
                        OutError = "'inputs.actions' entries must be strings";
                        return false;
                    }
                    const auto& NameRef = ActionName.get_ref<const std::string&>();
                    std::string Context;
                    if (!Actions.ApplyActionToFrame(NameRef, Frame, Context, OutError)) {
                        OutError = std::format("inputs.actions: {}", OutError);
                        return false;
                    }
                    ActionContexts[NameRef] = Context;
                }
            }
            if (InObject.contains("axes") && !InObject["axes"].is_null()) {
                if (!InObject["axes"].is_object()) {
                    OutError = "'inputs.axes' must be an object of axis name -> number";
                    return false;
                }
                for (const auto& AxisItem : InObject["axes"].items()) {
                    const std::string& AxisName = AxisItem.key();
                    const nlohmann::json& AxisValue = AxisItem.value();
                    if (!AxisValue.is_number()) {
                        OutError = std::format("inputs.axes.{} must be a number", AxisName);
                        return false;
                    }
                    std::string Context;
                    if (!Actions.ApplyAxisToFrame(AxisName, AxisValue.get<f32>(), Frame, Context, OutError)) {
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
    OutResult = nlohmann::json{
        {"frames_requested", Frames},
        {"frames_executed", Executed},
        {"total_frames", RStats.FramesExecuted},
        {"sim_ticks", RStats.SimTicksExecuted},
        {"simulation_paused", Paused},
    };
    if (Paused) {
        OutResult["paused_ticks_stepped"] = Frames - TargetRuntime.GetPendingSimulationSteps();
    }
    if (!ActionContexts.empty() || !AxisContexts.empty()) {
        // Which input context's binding each name resolved to (lets the agent spot a wrong-context guess).
        OutResult["resolved_inputs"] = {{"actions", std::move(ActionContexts)}, {"axes", std::move(AxisContexts)}};
    }
    if (Observe != nullptr) {
        OutResult["observe"] = BuildObservation(*Observe);
    }
    return true;
}

bool AgentDispatcher::ValidateObserveSpecification(const nlohmann::json& Specification, std::string& OutError) {
    if (!Specification.is_object()) {
        OutError = "'observe' must be an object";
        return false;
    }
    for (const auto& Item : Specification.items()) {
        const std::string& Key = Item.key();
        const nlohmann::json& Value = Item.value();
        if (Key == "entities") {
            if (!Value.is_array()) {
                OutError = "'observe.entities' must be an array of names or {name|uuid} objects";
                return false;
            }
            for (const nlohmann::json& Entry : Value) {
                if (!Entry.is_string() && !Entry.is_object()) {
                    OutError = "'observe.entities' entries must be a name string or an object";
                    return false;
                }
            }
        } else if (Key == "subsystems") {
            if (!Value.is_array() || !std::ranges::all_of(Value, [](const nlohmann::json& V) {
                    return V.is_string();
                })) {
                OutError = "'observe.subsystems' must be an array of subsystem names";
                return false;
            }
        } else if (Key == "game" || Key == "input") {
            if (!Value.is_boolean()) {
                OutError = std::format("'observe.{}' must be a boolean", Key);
                return false;
            }
        } else if (Key == "capture") {
            if (!Value.is_object() && !Value.is_boolean()) {
                OutError = "'observe.capture' must be a boolean or a render.capture params object";
                return false;
            }
        } else {
            OutError = std::format("unknown 'observe.{}' (expected entities, subsystems, game, input, capture)", Key);
            return false;
        }
    }
    return true;
}

nlohmann::json AgentDispatcher::BuildObservation(const nlohmann::json& Specification) {
    // Errors here are reported per item instead of failing the call, because the frames already ran.
    nlohmann::json Out = nlohmann::json::object();
    if (Specification.contains("entities")) {
        nlohmann::json Entities = nlohmann::json::array();
        for (const nlohmann::json& Item : Specification["entities"]) {
            nlohmann::json Query = Item.is_string() ? nlohmann::json{{"name", Item}} : Item;
            Query["subsystem"] = Query.value("subsystem", std::string{"all"});
            nlohmann::json Result;
            std::string Error;
            if (HandleSubsystemInspect(Query, Result, Error)) {
                Entities.push_back(std::move(Result));
            } else {
                Entities.push_back({{"query", Item}, {"error", Error}});
            }
        }
        Out["entities"] = std::move(Entities);
    }
    if (Specification.contains("subsystems")) {
        nlohmann::json Subsystems = nlohmann::json::object();
        for (const nlohmann::json& Name : Specification["subsystems"]) {
            nlohmann::json Result;
            std::string Error;
            if (HandleSubsystemInspect({{"subsystem", Name}}, Result, Error)) {
                Subsystems[Name.get<std::string>()] = std::move(Result);
            } else {
                Subsystems[Name.get<std::string>()] = {{"error", Error}};
            }
        }
        Out["subsystems"] = std::move(Subsystems);
    }
    if (Specification.value("game", false)) {
        Out["game"] = TargetRuntime.InspectGameModule();
    }
    if (Specification.value("input", false)) {
        Out["input"] = TargetRuntime.GetInputActions().InspectLastResolved();
    }
    if (Specification.contains("capture") &&
        !(Specification["capture"].is_boolean() && !Specification["capture"].get<bool>())) {
        const nlohmann::json CaptureParams =
            Specification["capture"].is_object() ? Specification["capture"] : nlohmann::json::object();
        nlohmann::json Result;
        std::string Error;
        if (HandleRenderCapture(CaptureParams, Result, Error)) {
            Out["capture"] = std::move(Result);
        } else {
            Out["capture"] = {{"error", Error}};
        }
    }
    return Out;
}

bool AgentDispatcher::HandleRenderCapture(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    if (!TargetRuntime.IsGraphicsActive()) {
        OutError = "GPU rendering is inactive on this Runtime instance (start with --render or --window)";
        return false;
    }

    ScopedVisualizationMode CaptureMode(TargetRuntime.GetEngineTuning());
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
    const nlohmann::json CenterRgba = nlohmann::json::array({
        Captured.Pixels[CenterOffset + 0],
        Captured.Pixels[CenterOffset + 1],
        Captured.Pixels[CenterOffset + 2],
        Captured.Pixels[CenterOffset + 3],
    });

    // Reproduction info (scene, camera, tick, Tuning, build) inside the PNG for capture.read / capture.restore.
    const std::string CaptureMetadataText = core::ToCanonicalJsonText(TargetRuntime.BuildCaptureMetadata());

    std::string ResolvedOutputPath;
    if (Params.contains("output_path") && Params["output_path"].is_string() &&
        !Params["output_path"].get_ref<const std::string&>().empty()) {
        ResolvedOutputPath =
            ResolveAgentWritePath(TargetRuntime, Params["output_path"].get_ref<const std::string&>(), OutError);
        if (ResolvedOutputPath.empty()) {
            return false;
        }
        if (!render::SavePng(ResolvedOutputPath, Captured, CaptureMetadataText)) {
            OutError = std::format("Failed to save PNG to '{}'", Params["output_path"].get<std::string>());
            return false;
        }
    }

    OutResult = nlohmann::json{
        {"width", Captured.Width},
        {"height", Captured.Height},
        {"output_path", ResolvedOutputPath},
        {"non_background_pixels", NonBackgroundPixels},
        {"mean_luminance", PixelCount > 0 ? (LumaSum / static_cast<f64>(PixelCount)) : 0.0},
        {"center_pixel_rgba", CenterRgba},
        {"visualization_mode", TargetRuntime.GetEngineTuning().ToJson()["engine"]["visualization_mode"]},
    };

    if (Params.contains("golden_path") && Params["golden_path"].is_string() &&
        !Params["golden_path"].get_ref<const std::string&>().empty()) {
        const std::string RawGolden = Params["golden_path"].get<std::string>();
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
        const bool WantDiffImage = Params.contains("diff_output_path") && Params["diff_output_path"].is_string() &&
            !Params["diff_output_path"].get_ref<const std::string&>().empty();
        std::string DiffPath;
        if (WantDiffImage) {
            DiffPath = ResolveAgentWritePath(
                TargetRuntime,
                Params["diff_output_path"].get_ref<const std::string&>(),
                OutError
            );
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

bool AgentDispatcher::HandleCaptureRead(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    nlohmann::json Metadata;
    if (!ReadCaptureMetadataParam(Params, Metadata, OutError)) {
        return false;
    }
    OutResult = nlohmann::json{{"metadata", std::move(Metadata)}};
    return true;
}

bool AgentDispatcher::HandleCaptureRestore(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    nlohmann::json Metadata;
    if (!ReadCaptureMetadataParam(Params, Metadata, OutError)) {
        return false;
    }
    bool LoadScene = true;
    if (!ReadOptionalBool(Params, "load_scene", true, LoadScene, OutError)) {
        return false;
    }

    std::string ScenePath;
    if (Metadata.contains("scene") && Metadata["scene"].is_string()) {
        ScenePath = Metadata["scene"].get<std::string>();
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

    nlohmann::json Applied;
    if (!TargetRuntime.ApplyCaptureView(Metadata, Applied, OutError)) {
        return false;
    }

    const core::BuildInfo Build = core::GetBuildInfo();
    std::string CapturedCommit;
    std::string CapturedConfig;
    if (Metadata.contains("build") && Metadata["build"].is_object()) {
        const nlohmann::json& BuildJson = Metadata["build"];
        if (BuildJson.contains("commit") && BuildJson["commit"].is_string()) {
            CapturedCommit = BuildJson["commit"].get<std::string>();
        }
        if (BuildJson.contains("config") && BuildJson["config"].is_string()) {
            CapturedConfig = BuildJson["config"].get<std::string>();
        }
    }
    OutResult = std::move(Applied);
    OutResult["scene"] = ScenePath;
    OutResult["scene_loaded"] = SceneLoaded;
    OutResult["captured_build"] = Metadata.contains("build") ? Metadata["build"] : nlohmann::json(nullptr);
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
    const nlohmann::json& Params,
    nlohmann::json& OutMetadata,
    std::string& OutError
) {
    if (!Params.contains("path") || !Params["path"].is_string()) {
        OutError = "missing string parameter 'path' (a capture PNG, e.g. 'captures/<name>.png')";
        return false;
    }
    const auto& Path = Params["path"].get_ref<const std::string&>();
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
    OutMetadata = nlohmann::json::parse(Text, nullptr, false);
    if (OutMetadata.is_discarded() || !OutMetadata.is_object()) {
        OutError = std::format("'{}' capture metadata is not a JSON object", Path);
        return false;
    }
    return true;
}

bool AgentDispatcher::HandlePerformanceSnapshot(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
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

bool AgentDispatcher::HandleSceneLoad(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
    if (!Params.contains("path") || !Params["path"].is_string()) {
        OutError = "missing string parameter 'path'";
        return false;
    }
    const auto& Path = Params["path"].get_ref<const std::string&>();
    if (ResolveAgentReadPath(TargetRuntime, Path, OutError).empty()) {
        return false;
    }
    if (!TargetRuntime.LoadScene(Path, OutError)) {
        return false;
    }
    PLANA_LOG_INFO(Agent, "Loaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    OutResult = nlohmann::json{
        {"loaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
    return true;
}

bool AgentDispatcher::HandleSceneSave(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
    if (!Params.contains("path") || !Params["path"].is_string()) {
        OutError = "missing string parameter 'path'";
        return false;
    }
    const auto& Path = Params["path"].get_ref<const std::string&>();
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
    nlohmann::json PrefabsJson = nlohmann::json::array();
    for (const world::PrefabPatchBack& Patch : Prefabs) {
        PrefabsJson.push_back(
            nlohmann::json{{"path", Patch.Prefab.GetPath()}, {"live_instances", Patch.InstanceCount}}
        );
    }
    nlohmann::json SkippedJson = nlohmann::json::array();
    for (const core::Uuid& Id : Skipped) {
        SkippedJson.push_back(Id.ToString());
    }
    OutResult = nlohmann::json{
        {"saved", true},
        {"path", PhysicalPath},
        {"edited_entities", EditedEntities},
        {"skipped_uuids", std::move(SkippedJson)},
        {"prefabs", std::move(PrefabsJson)},
    };
    return true;
}

bool AgentDispatcher::HandleSceneReload(
    const nlohmann::json& /*Params*/,
    nlohmann::json& OutResult,
    std::string& OutError
) {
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
    OutResult = nlohmann::json{
        {"reloaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
        {"discarded_edited_entities", DiscardedEdits},
    };
    return true;
}

bool AgentDispatcher::HandleSceneClear(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
    std::string NewName;
    if (!ReadOptionalString(Params, "scene_name", "empty", NewName, OutError)) {
        return false;
    }
    TargetRuntime.ClearWorldScene(NewName);
    OutResult = nlohmann::json{
        {"cleared", true},
        {"scene_name", NewName},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
    return true;
}

bool AgentDispatcher::HandleTimeline(
    std::string_view Action,
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    // Target: uuid / name, or the first timeline in entity order.
    world::EntityId Entity{};
    const bool Explicit = (Params.contains("uuid") && !Params["uuid"].is_null()) ||
        (Params.contains("name") && !Params["name"].is_null());
    if (Explicit) {
        if (!ResolveTargetEntity(WorldRef, Params, Entity, OutError)) {
            return false;
        }
    } else {
        WorldRef.EachDeterministic<world::TimelineComponent>([&](world::EntityId Candidate, world::TimelineComponent&) {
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
        if (!Params.contains("time_sec")) {
            OutError = "timeline.seek requires 'time_sec'";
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
        if (Params.contains("play") && !Params["play"].is_null()) {
            if (!Params["play"].is_boolean()) {
                OutError = "'play' must be a boolean";
                return false;
            }
            Play = Params["play"].get<bool>();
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
        return nlohmann::json{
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
    OutResult = nlohmann::json{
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

bool AgentDispatcher::HandleTuningGet(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
    std::string Domain = "engine";
    if (!ReadOptionalString(Params, "domain", "engine", Domain, OutError)) {
        return false;
    }
    return TargetRuntime.GetTuningRegistry().InspectDomain(Domain, OutResult, OutError);
}

bool AgentDispatcher::HandleTuningPatch(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    // The tool schema already refused other keys, non-string 'domain' / 'profile' and a missing or non-object 'patch'.
    const std::string Domain = Params.value("domain", std::string("engine"));
    const std::string ProfileName = Params.value("profile", std::string());
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeTuningPatch(TargetRuntime, Domain);
    }
    return TargetRuntime.GetTuningRegistry().PatchDomain(Domain, Params["patch"], ProfileName, OutResult, OutError);
}

bool AgentDispatcher::HandleMaterial(
    std::string_view Action,
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    if (Action == "get") {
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
        OutResult = nlohmann::json{{"reset", TargetRuntime.ResetMaterialOverrides(Path)}};
        return true;
    }
    if (Path.empty()) {
        OutError = "material.patch needs path (<model>/mat_<n>, from material.get)";
        return false;
    }
    if (!Params.contains("fields")) {
        OutError = "material.patch needs fields (an object of .cook.json material keys)";
        return false;
    }
    return TargetRuntime.PatchMaterial(Path, Params["fields"], OutResult, OutError);
}

namespace {

// Reads the optional "category" parameter: a LogCategory name such as "Physics". OutCategory stays empty when the
// parameter is missing.
bool ReadOptionalLogCategory(
    const nlohmann::json& Params,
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
nlohmann::json LogMinLevelsJson() {
    nlohmann::json MinLevels = nlohmann::json::object();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        MinLevels[std::string(core::Logger::CategoryToString(Category))] =
            core::ToLowerAscii(core::Logger::LevelToString(core::Logger::GetMinLevel(Category)));
    }
    return MinLevels;
}

}  // namespace

bool AgentDispatcher::HandleLogRead(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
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

    nlohmann::json Lines = nlohmann::json::array();
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        nlohmann::json Line{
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
        Lines.push_back(std::move(Line));
    }
    OutResult = nlohmann::json{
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

bool AgentDispatcher::HandleWorldSendRequest(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    std::string TypeName;
    if (!ReadOptionalString(Params, "type", {}, TypeName, OutError)) {
        return false;
    }
    const nlohmann::json Fields = Params.contains("fields") ? Params["fields"] : nlohmann::json::object();
    if (!WorldRef.SendRequestJson(TypeName, Fields, OutError)) {
        std::string Known;
        for (const core::TypeDescriptor* Description : WorldRef.GetRequestTypes()) {
            Known += Known.empty() ? Description->Name : ", " + Description->Name;
        }
        OutError = std::format("{} (request types: {})", OutError, Known);
        return false;
    }
    OutResult = nlohmann::json{{"sent", true}, {"type", TypeName}};
    return true;
}

bool AgentDispatcher::HandleLogSetLevel(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    std::string LevelName;
    std::optional<core::LogCategory> OnlyCategory;
    if (!ReadOptionalString(Params, "level", {}, LevelName, OutError) ||
        !ReadOptionalLogCategory(Params, OnlyCategory, OutError)) {
        return false;
    }
    core::LogLevel Level = core::LogLevel::Info;
    if (!core::TryParseLogLevel(LevelName, Level)) {
        OutError = std::format("log.set_level needs level (debug, info, warn, error, fatal), got '{}'", LevelName);
        return false;
    }
    if (OnlyCategory.has_value()) {
        core::Logger::SetMinLevel(*OnlyCategory, Level);
    } else {
        core::Logger::SetMinLevel(Level);
    }
    OutResult = nlohmann::json{{"min_levels", LogMinLevelsJson()}};
    return true;
}

bool AgentDispatcher::HandleSimSetSpeed(
    const nlohmann::json& Params,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    if (!Params.contains("speed")) {
        OutError = std::format(
            "sim.set_speed needs speed ({} to {}; 1 = normal, 0.25 = quarter speed, 2 = double)",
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
    OutResult = nlohmann::json{
        {"speed", TargetRuntime.GetPlaySpeed()},
        {"previous_speed", Previous},
        {"paused", TargetRuntime.IsSimulationPaused()},
    };
    return true;
}

bool AgentDispatcher::HandleDebugDraw(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError) {
    std::string Kind;
    u32 Duration = 1u;
    bool DepthTest = true;
    if (!ReadOptionalString(Params, "kind", "line", Kind, OutError) ||
        !ReadOptionalU32(Params, "duration_frames", 1u, Duration, OutError) ||
        !ReadOptionalBool(Params, "depth_test", true, DepthTest, OutError)) {
        return false;
    }

    core::Vec4 Color{0.25f, 0.95f, 0.40f, 1.0f};
    if (Params.contains("color")) {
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
        if (!Params.contains("start") || !Params.contains("end") ||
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
        if (Params.contains("center") &&
            !core::FieldCodec<core::WorldPosition64>::FromJson(Params["center"], Center, Error)) {
            OutError = std::format("center: {}", Error);
            return false;
        }
        if (Params.contains("half_extents") &&
            !core::FieldCodec<core::Vec3>::FromJson(Params["half_extents"], HalfExtents, Error)) {
            OutError = std::format("half_extents: {}", Error);
            return false;
        }
        Debug.AddWireBox(Center, HalfExtents, core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, Color, DepthTest, Duration);
    } else if (Kind == "sphere") {
        core::WorldPosition64 Center{};
        std::string Error;
        if (Params.contains("center") &&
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
        if (Params.contains("origin") &&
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
        OutError = std::format("unknown debug.draw kind '{}'", Kind);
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
    nlohmann::json ComponentProperties = nlohmann::json::object();
    for (const core::TypeDescriptor* Description : SourceWorld.GetRegisteredComponents()) {
        if (Description->Name != "Name") {
            ComponentProperties[Description->Name] = Description->BuildJsonSchema();
        }
    }
    const nlohmann::json ComponentsMapSchema{
        {"type", "object"},
        {"properties", ComponentProperties},
        {"additionalProperties", false},
    };
    const nlohmann::json Vector2Schema{
        {"type", "array"},
        {"items", {{"type", "number"}}},
        {"minItems", 2},
        {"maxItems", 2},
    };
    const nlohmann::json WorldPositionSchema{
        {"type", "array"},
        {"items", {{"type", "number"}}},
        {"minItems", 3},
        {"maxItems", 3},
    };

    std::vector<AgentToolSpecification> Tools;
    nlohmann::json LogCategoryNames = nlohmann::json::array();
    for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
        LogCategoryNames.push_back(std::string(core::Logger::CategoryToString(Category)));
    }
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "world_query",
            .RpcMethod = "world.query",
            .Kind = AgentToolKind::Query,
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
            .McpName = "subsystem_inspect",
            .RpcMethod = "subsystem.inspect",
            .Kind = AgentToolKind::Query,
            .Description =
                "Inspect live engine subsystem state as structured JSON, or inspect per-entity runtime state "
                "(AnimationGraph/2D BlendSpace/IK/Retarget/Morphs, Jolt Physics/Ragdoll) by specifying uuid or a "
                "unique "
                "name. 'game' returns the game module's rule state (IGameModule::Inspect)",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"subsystem",
                      {{"type", "string"},
                       {"enum", {"all",  "runtime",   "world",  "render",     "rhi",    "platform",      "jobs",
                                 "vfs",  "watcher",   "tuning", "asset",      "assets", "asset_manager", "physics",
                                 "anim", "animation", "input",  "camera_rig", "game",   "agent",         "audio"}}}},
                     {"name", {{"type", "string"}}},
                     {"uuid", {{"type", "string"}}},
                 }},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "entity_spawn",
            .RpcMethod = "entity.spawn",
            .Kind = AgentToolKind::Edit,
            .Description = "Spawn an ECS entity in WorldPosition64 coordinates with declarative components. Axes: "
                           "right-handed, +Y up, meters; every entity (cameras too) faces local +Z, right is local "
                           "-X. look_at turns local +Z toward the point",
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
            .McpName = "prefab_spawn",
            .RpcMethod = "prefab.spawn",
            .Kind = AgentToolKind::Edit,
            .Description =
                "Spawn a whole prefab instance (engine:// or game://prefabs/<name>.prefab.json) in "
                "WorldPosition64 coordinates. The file and every instance uuid are checked first; on any "
                "error nothing is spawned. Returns the root entity and entity_uuids of the instance. "
                "look_at turns the root's local +Z toward the point. parent (an entity uuid) attaches the root "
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
            .McpName = "prefab_create",
            .RpcMethod = "prefab.create",
            .Kind = AgentToolKind::Edit,
            .Description = "Save an entity and its children as a new prefab file (engine:// or "
                           "game://prefabs/<name>.prefab.json; an existing file is refused) and turn them into an "
                           "instance of it: the root keeps its uuid, name, placement and parent, the children get "
                           "prefab instance uuids. Entities already in a prefab instance, or links to entities outside "
                           "the selection, are refused. Writes the file right away; the scene records the instance "
                           "root for scene.save",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"uuid", {{"type", "string"}}}, {"path", {{"type", "string"}}}}},
                {"required", {"uuid", "path"}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "prefab_thumbnail",
            .RpcMethod = "prefab.thumbnail",
            .Kind = AgentToolKind::Control,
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
            .McpName = "entity_patch",
            .RpcMethod = "entity.patch",
            .Kind = AgentToolKind::Edit,
            .Description = "Modify or destroy an existing entity by uuid or unique name (partial field "
                           "patch). destroy also removes its children (entities whose ChildOf chain leads to it) "
                           "and returns every removed uuid in destroyed_uuids. Axes: right-handed, +Y up, meters; "
                           "every entity (cameras too) faces local +Z, "
                           "right is local -X. look_at turns local +Z toward the point",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"uuid", {{"type", "string"}}},
                     {"name", {{"type", "string"}}},
                     {"destroy", {{"type", "boolean"}}},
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
            .McpName = "sim_step",
            .RpcMethod = "sim.step",
            .Kind = AgentToolKind::Control,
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
            .McpName = "world_send_request",
            .RpcMethod = "world.send_request",
            .Kind = AgentToolKind::Control,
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
            .McpName = "sim_set_speed",
            .RpcMethod = "sim.set_speed",
            .Kind = AgentToolKind::Control,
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
            .McpName = "render_capture",
            .RpcMethod = "render.capture",
            .Kind = AgentToolKind::Control,
            .Description = "Render the current scene offscreen, save PNG, and optionally run Golden Image "
                           "SSIM/RMSE verification. Paths are logical VFS paths only: write PNGs under "
                           "'captures/<name>.png' (absolute and '..' paths are rejected). visualization_mode renders "
                           "this one capture in a Visualization mode and then restores the current one: Lit, Unlit, "
                           "BaseColor, LightingOnly, DetailLighting, WorldNormal, OrmMaterial, Roughness, Metallic, "
                           "ShadingModel, Wireframe, MeshLod, SceneDepth, MotionVectors, LightComplexity, "
                           "CsmCascades, ScreenOcclusion, ToonRamp, ToonShadow, ToonFaceSdf, PartRole (colors: "
                           "tuning_get engine visualization_mode description). To keep a mode on, "
                           "tuning_patch engine {\"visualization_mode\": ...}. The PNG metadata records the mode",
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

    const nlohmann::json CapturePathSchema{
        {"type", "object"},
        {"properties", {{"path", {{"type", "string"}}}}},
        {"required", {"path"}},
    };
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "capture_read",
            .RpcMethod = "capture.read",
            .Kind = AgentToolKind::Query,
            .Description = "Read the reproduction info inside an engine capture PNG (render_capture or the PrtScr key "
                           "in a window): build commit/config, scene, frame/sim_tick, camera Transform/Camera, "
                           "timeline times, engine Tuning (tone_mapper, visualization_mode, ...). path is a logical "
                           "VFS path such as 'captures/<name>.png'",
            .InputSchema = CapturePathSchema,
        }
    );
    nlohmann::json RestoreSchema = CapturePathSchema;
    RestoreSchema["properties"]["load_scene"] = {{"type", "boolean"}};
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "capture_restore",
            .RpcMethod = "capture.restore",
            .Kind = AgentToolKind::Control,
            .Description = "Put the view of an engine capture PNG back: loads its scene (load_scene=false keeps the "
                           "loaded one), applies its engine Tuning, seeks its timelines to the captured time "
                           "(paused) and moves the camera there; then render_capture shows the same view. Live only "
                           "(never saved by scene_save). Physics and SpringBone state are not restored, and live "
                           "material_patch / unsaved entity edits are only reported in warnings. Check same_commit "
                           "and same_config in the reply before comparing pixels",
            .InputSchema = RestoreSchema,
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "log_read",
            .RpcMethod = "log.read",
            .Kind = AgentToolKind::Query,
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
            .McpName = "log_set_level",
            .RpcMethod = "log.set_level",
            .Kind = AgentToolKind::Control,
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
            .McpName = "perf_snapshot",
            .RpcMethod = "perf.snapshot",
            .Kind = AgentToolKind::Query,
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
            .McpName = "scene_load",
            .RpcMethod = "scene.load",
            .Kind = AgentToolKind::Control,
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
            .McpName = "scene_save",
            .RpcMethod = "scene.save",
            .Kind = AgentToolKind::Control,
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
            .McpName = "scene_reload",
            .RpcMethod = "scene.reload",
            .Kind = AgentToolKind::Control,
            .Description = "Restart the loaded scene: read its .scene.json file from disk again and reset the "
                           "simulation to the file's starting state. Unsaved entity_spawn / entity_patch changes "
                           "are discarded (scene_save first to keep them); live tuning_patch values stay. Fails "
                           "when no scene file is loaded",
            .InputSchema = {{"type", "object"}, {"properties", nlohmann::json::object()}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "scene_clear",
            .RpcMethod = "scene.clear",
            .Kind = AgentToolKind::Control,
            .Description = "Clear all entities and switch to an empty scene",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"scene_name", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "tuning_get",
            .RpcMethod = "tuning.get",
            .Kind = AgentToolKind::Query,
            .Description = "Read current tuning parameters for any registered tuning domain or 'all'",
            .InputSchema = {
                {"type", "object"},
                {"properties", {{"domain", {{"type", "string"}}}}},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "tuning_patch",
            .RpcMethod = "tuning.patch",
            .Kind = AgentToolKind::Control,
            .Description = "Patch fields of a registered engine or game tuning domain without restart: patch holds "
                           "fields only (tuning_get shows them), profile names a non-default profile. Live only: "
                           "nothing writes it back, so edit the tuning JSON file (hot reloaded) to keep a change",
            .InputSchema = {
                {"type", "object"},
                {"properties",
                 {
                     {"domain", {{"type", "string"}, {"description", "Tuning domain (default engine)"}}},
                     {"patch",
                      {{"type", "object"}, {"description", R"(Fields to change, e.g. {"tone_mapper": "Aces"})"}}},
                     {"profile",
                      {{"type", "string"}, {"description", "Profile to patch; leave out for the default profile"}}},
                 }},
                {"required", {"patch"}},
                {"additionalProperties", false},
            },
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "debug_draw",
            .RpcMethod = "debug.draw",
            .Kind = AgentToolKind::Control,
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

    const nlohmann::json TimelineTarget = {
        {"uuid", {{"type", "string"}}},
        {"name", {{"type", "string"}}},
    };
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "timeline_play",
            .RpcMethod = "timeline.play",
            .Kind = AgentToolKind::Control,
            .Description = "Play a Timeline (default: the first one) from its current time on the audio clock",
            .InputSchema = {{"type", "object"}, {"properties", TimelineTarget}},
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "timeline_pause",
            .RpcMethod = "timeline.pause",
            .Kind = AgentToolKind::Control,
            .Description = "Pause a Timeline: time and music hold while the simulation keeps running",
            .InputSchema = {{"type", "object"}, {"properties", TimelineTarget}},
        }
    );
    nlohmann::json SeekProperties = TimelineTarget;
    SeekProperties["time_sec"] = {{"type", "number"}, {"minimum", 0}};
    SeekProperties["play"] = {{"type", "boolean"}};
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "timeline_seek",
            .RpcMethod = "timeline.seek",
            .Kind = AgentToolKind::Control,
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
            .McpName = "timeline_inspect",
            .RpcMethod = "timeline.inspect",
            .Kind = AgentToolKind::Query,
            .Description = "Timeline state: time, duration, audio clock, cut / seek counts, resolved bindings",
            .InputSchema = {{"type", "object"}, {"properties", TimelineTarget}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "engine_quit",
            .RpcMethod = "engine.quit",
            .Kind = AgentToolKind::Control,
            .Description = "Quit the running engine: its window closes and the process exits after this reply, so "
                           "every later tool call fails until the user starts the engine again. Unsaved "
                           "entity_spawn / entity_patch changes are lost (scene_save first to keep them). Quit "
                           "only when the user asks or at the end of a headless batch job; to restart the scene "
                           "use scene_reload instead",
            .InputSchema = {{"type", "object"}, {"properties", nlohmann::json::object()}},
        }
    );

    Tools.push_back(
        AgentToolSpecification{
            .McpName = "engine_rebuild_restart",
            .RpcMethod = "engine.rebuild_restart",
            .Kind = AgentToolKind::Control,
            .Description = "After changing C++ code: when your reply ends, the engine quits, rebuilds its "
                           "executables, starts again in the same scene and the conversation continues with a "
                           "message carrying the build result (on a failed build the previous executable starts "
                           "and the message has the compiler errors). Works only from the DevTools AI chat. "
                           "Unsaved scene changes are lost, so ask the user about saving first when there are any",
            .InputSchema = {{"type", "object"}, {"properties", nlohmann::json::object()}},
        }
    );

    const nlohmann::json NumberArray{{"type", "array"}, {"items", {{"type", "number"}}}};
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "material_get",
            .RpcMethod = "material.get",
            .Kind = AgentToolKind::Query,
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
            .McpName = "material_patch",
            .RpcMethod = "material.patch",
            .Kind = AgentToolKind::Control,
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
            .McpName = "material_reset",
            .RpcMethod = "material.reset",
            .Kind = AgentToolKind::Control,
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
            .McpName = "replay_save",
            .RpcMethod = "replay.save",
            .Kind = AgentToolKind::Control,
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
            .McpName = "replay_play",
            .RpcMethod = "replay.play",
            .Kind = AgentToolKind::Control,
            .Description = "Replay a .replay.json file: restore its start state (like scene_reload, unsaved scene "
                           "changes are dropped) and feed its recorded input tick by tick instead of live input. "
                           "watch_last_sec: run everything before the last N seconds fast and play those at the play "
                           "speed (default: play all). run_to_end: run the whole replay inside this call (no "
                           "watching) and return the result. At the end the simulation pauses on the last recorded "
                           "tick; replay_status says whether the state matches the recording (same build and "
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
            .McpName = "replay_status",
            .RpcMethod = "replay.status",
            .Kind = AgentToolKind::Query,
            .Description = "Replay progress and result (phase idle / playing / finished / stopped, tick, matches "
                           "with expected and actual state hash) and what is being recorded now (start tick, ticks, "
                           "changes a replay would not repeat)",
            .InputSchema = {{"type", "object"}, {"properties", nlohmann::json::object()}},
        }
    );
    Tools.push_back(
        AgentToolSpecification{
            .McpName = "replay_stop",
            .RpcMethod = "replay.stop",
            .Kind = AgentToolKind::Control,
            .Description = "Stop a running replay; live input drives the game again from the current state",
            .InputSchema = {{"type", "object"}, {"properties", nlohmann::json::object()}},
        }
    );

    for (AgentToolSpecification& Tool : Tools) {
        switch (Tool.Kind) {
            case AgentToolKind::Query:
                Tool.Description += ". [query: reads only]";
                break;
            case AgentToolKind::Edit:
                Tool.Description += ". [edit: recorded for scene.save]";
                break;
            case AgentToolKind::Control:
                Tool.Description += ". [control: drives the running engine; scene.save never keeps it]";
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

const AgentToolSpecification* AgentDispatcher::FindTool(std::string_view RpcMethod) {
    // Game modules register components at startup, so the catalog (whose component schemas follow the registry) is
    // rebuilt only when the number of registered components changes.
    const usize ComponentCount = TargetRuntime.GetWorld().GetRegisteredComponents().size();
    if (CachedToolCatalog.empty() || CachedToolCatalogComponentCount != ComponentCount) {
        CachedToolCatalog = BuildToolCatalog();
        CachedToolCatalogComponentCount = ComponentCount;
    }
    const auto It = std::ranges::find(CachedToolCatalog, RpcMethod, &AgentToolSpecification::RpcMethod);
    return It == CachedToolCatalog.end() ? nullptr : &*It;
}

std::vector<AgentToolSpecification> AgentDispatcher::BuildDefaultToolCatalog() {
    world::World DefaultWorld;
    runtime::Runtime::RegisterEngineComponents(DefaultWorld);
    return BuildToolCatalogForWorld(DefaultWorld);
}

nlohmann::json AgentDispatcher::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::agent::AgentDispatcher"},
        {"requests_handled", RequestsHandled},
        {"errors_returned", ErrorsReturned},
        {"quit_requested", QuitRequested},
    };
}

}  // namespace plana::agent
