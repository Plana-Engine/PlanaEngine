// Agent entity tools: world_query, engine_state, entity_inspect/spawn/despawn/patch, entity_local_to_world,
// world_send_request and world_read_messages.

#include <array>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

void RecordPatchForUndo(
    AgentUndoJournal& Journal,
    const world::World& SourceWorld,
    world::EntityId Target,
    bool ChangesName,
    const core::Json* ComponentPatch,
    const std::vector<std::string>& RemoveNames,
    bool HasLookAt
) {
    if (ChangesName) {
        Journal.BeforeName(SourceWorld, Target);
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

// {"Transform": {"rotation": ...}} that turns Entity's -Z toward Point from where it stands (no Transform yet: the
// origin), in the JSON form entity_patch takes.
core::Json LookAtRotationPatch(
    const world::World& SourceWorld,
    world::EntityId Entity,
    const core::WorldPosition64& Point
) {
    const auto* const Current = SourceWorld.TryGet<world::TransformComponent>(Entity);
    world::TransformComponent Turned = Current != nullptr ? *Current : world::TransformComponent{};
    Turned.SetLookAt(Point);
    const core::Json Fields = world::TransformComponent::DescribeType().ToJson(&Turned, core::FieldFilter::Editable);
    return core::Json{{world::TransformComponent::DescribeType().Name, core::Json{{"rotation", Fields["rotation"]}}}};
}

core::Result<void> ValidateTransformParenting(
    const world::World& TargetWorld,
    world::EntityId Entity,
    const core::Json* ComponentsJson,
    bool HasLookAt
) {
    const core::Json* ChildOfJson = nullptr;
    if (ComponentsJson != nullptr && ComponentsJson->IsObject() && ComponentsJson->Contains("ChildOf") &&
        (*ComponentsJson)["ChildOf"].IsObject()) {
        ChildOfJson = &(*ComponentsJson)["ChildOf"];
    }
    core::Uuid ParentId{};
    if (ChildOfJson != nullptr && ChildOfJson->Contains("parent")) {
        const core::Result<core::Uuid> Parsed = core::FieldCodec<core::Uuid>::FromJson((*ChildOfJson)["parent"]);
        if (!Parsed) {
            return {};  // The component validation reports the malformed value.
        }
        ParentId = *Parsed;
    } else if (const auto* Current = TargetWorld.TryGet<world::ChildOfComponent>(Entity)) {
        ParentId = Current->Parent.Id;
    }
    if (!ParentId.IsValid()) {
        return {};
    }

    if (HasLookAt) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "look_at cannot aim an entity with a ChildOf parent (its rotation is relative to the parent); set "
            "Transform.rotation in the parent's space instead"
        );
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
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "ChildOf is not allowed with the {} component: it only works on an entity without a parent",
                RootOnly
            )
        );
    }
    if (core::Result<void> Valid = TargetWorld.ValidateParent(Entity, ParentId); !Valid) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Valid).error().Message);
    }
    return {};
}

}  // namespace

core::Result<core::Json> AgentDispatcher::HandleWorldQuery(const core::Json& Params) {
    const bool UiWorld = Params["world"].AsString() != nullptr && *Params["world"].AsString() == "ui";
    const world::World* Target = UiWorld ? TargetRuntime.GetUiWorld() : &TargetRuntime.GetWorld();
    if (Target == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "this runtime has no UI (no graphics)");
    }
    const world::World& WorldRef = *Target;

    std::vector<std::string> WithComponents;
    std::vector<std::string> WithoutComponents;
    if (Params.Contains("with_components")) {
        for (const auto& Entry : Params["with_components"].Elements()) {
            WithComponents.push_back(*Entry.AsString());
        }
    }
    if (Params.Contains("without_components")) {
        for (const auto& Entry : Params["without_components"].Elements()) {
            WithoutComponents.push_back(*Entry.AsString());
        }
    }

    AgentParamsReader Reader(Params);
    const std::string ExactName = Reader.ReadString("name");
    const std::string NameContains = Reader.ReadString("name_contains");
    const std::string ExactTag = Reader.ReadString("tag");
    const std::string UuidFilter = Reader.ReadString("uuid");
    const bool IncludeComponents = Reader.ReadBool("include_components", true);
    const bool IncludeSchemas = Reader.ReadBool("include_schemas", false);
    const bool IncludeResources = Reader.ReadBool("include_resources", false);
    const auto Limit = static_cast<usize>(Reader.ReadU64("limit", 10000));
    const auto Offset = static_cast<usize>(Reader.ReadU64("offset", 0));
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    const std::vector<world::EntityId> AllAlive = WorldRef.GetAliveEntitiesSorted();
    core::Json MatchedEntities = core::Json::MakeArray();
    usize MatchIndex = 0;

    for (const world::EntityId Entity : AllAlive) {
        if (!UuidFilter.empty() && WorldRef.GetUuid(Entity).ToString() != UuidFilter) {
            continue;
        }

        const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(Entity);
        const std::string EntityName = NameEntry != nullptr ? NameEntry->Name : std::string{};
        const auto* TagEntry = WorldRef.TryGet<world::TagComponent>(Entity);
        const std::string EntityTag = TagEntry != nullptr ? TagEntry->Tag : std::string{};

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
                MatchedEntities.PushBack(WorldRef.SerializeEntity(Entity, core::FieldFilter::All));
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

    core::Json Response{
        {"scene_name", WorldRef.GetSceneName()},
        {"total_alive", AllAlive.size()},
        {"matched_count", MatchIndex},
        {"entities", std::move(MatchedEntities)},
    };

    if (IncludeResources) {
        core::Json Resources = core::Json::MakeObject();
        for (const world::TuningSlot& Slot : WorldRef.GetTunings()) {
            Resources[std::string(Slot.Name)] = WorldRef.TuningToJson(Slot.Name);
        }
        const core::Json GameResources = WorldRef.SerializeGameResources();
        for (const auto& [Name, Fields] : GameResources.Members()) {
            Resources[Name] = Fields;
        }
        Response["resources"] = std::move(Resources);
    }

    if (IncludeSchemas) {
        core::Json Schemas = core::Json::MakeObject();
        for (const core::TypeDescriptor* Description : WorldRef.GetRegisteredComponents()) {
            Schemas[Description->Name] = Description->BuildJsonSchema();
        }
        Response["component_schemas"] = std::move(Schemas);
        core::Json RequestSchemas = core::Json::MakeObject();
        for (const core::TypeDescriptor* Description : WorldRef.GetRequestTypes()) {
            RequestSchemas[Description->Name] = Description->BuildJsonSchema();
        }
        Response["request_schemas"] = std::move(RequestSchemas);
        core::Json MessageSchemas = core::Json::MakeObject();
        for (const core::TypeDescriptor* Description : WorldRef.GetMessageTypes()) {
            MessageSchemas[Description->Name] = Description->BuildJsonSchema();
        }
        Response["message_schemas"] = std::move(MessageSchemas);
    }

    return Response;
}

core::Result<core::Json> AgentDispatcher::HandleEngineState(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const std::string Target = Reader.ReadString("subsystem", "all");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    if (Target == "all") {
        core::Json Response = TargetRuntime.Inspect();
        Response["agent_dispatcher"] = Inspect();
        return Response;
    }
    if (Target == "agent") {
        return Inspect();
    }
    if (core::Json Response; TargetRuntime.InspectEngineState(Target, Response)) {
        return Response;
    }

    return core::Fail(core::ErrorCode::InvalidData, std::format("unknown subsystem '{}'", Target));
}

core::Result<core::Json> AgentDispatcher::HandleEntityInspect(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const world::EntityId TargetEntity = *Resolved;
    const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(TargetEntity);
    core::Json Response{
        {"uuid", WorldRef.GetUuid(TargetEntity).ToString()},
        {"name", (NameEntry != nullptr) ? NameEntry->Name : std::string{}},
    };
    const core::Json EngineState = TargetRuntime.InspectEntityEngineState(TargetEntity);
    for (const auto& [Key, Value] : EngineState.Members()) {
        Response[Key] = Value;
    }
    return Response;
}

core::Result<core::Json> AgentDispatcher::HandleEntityLocalToWorld(const core::Json& Params) {
    const world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(TargetRuntime.GetWorld(), Params);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const auto* Anchor = WorldRef.TryGet<world::GlobalTransformComponent>(*Resolved);
    if (Anchor == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "the anchor has no Transform, so there is no pose to place by");
    }
    const auto Number = [](const core::Json& Array, usize Index) {
        return Array[Index].AsF64().value_or(0.0);
    };
    const glm::dquat AnchorRotation{Anchor->Rotation};
    core::Json WorldPoints = core::Json::MakeArray();
    for (const core::Json& Point : Params["points"].Elements()) {
        const core::Json& Local = Point["position"];
        const core::DVec3 LocalPosition{Number(Local, 0), Number(Local, 1), Number(Local, 2)};
        core::Quat LocalRotation{1.0f, 0.0f, 0.0f, 0.0f};
        if (const core::Json* Rotation = Point.Find("rotation")) {
            core::Result<core::Quat> Parsed = core::FieldCodec<core::Quat>::FromJson(*Rotation);
            if (!Parsed) {
                return core::Fail(std::move(Parsed).error().WithContext("a point's rotation"));
            }
            LocalRotation = *Parsed;
        }
        const core::WorldPosition64 Position = Anchor->Position.Translated(AnchorRotation * LocalPosition);
        const core::Quat Rotation = glm::normalize(Anchor->Rotation * LocalRotation);
        WorldPoints.PushBack(
            core::Json{
                {"position", {Position.X, Position.Y, Position.Z}},
                {"rotation", core::FieldCodec<core::Quat>::ToJson(Rotation)},
            }
        );
    }
    const auto* NameEntry = WorldRef.TryGet<world::NameComponent>(*Resolved);
    return core::Json{
        {"anchor",
         {
             {"uuid", WorldRef.GetUuid(*Resolved).ToString()},
             {"name", NameEntry != nullptr ? NameEntry->Name : std::string{}},
         }},
        {"points", std::move(WorldPoints)},
    };
}

core::Result<core::Json> AgentDispatcher::HandleEntitySpawn(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();

    core::Uuid ExplicitUuid{};
    if (Params.Contains("uuid") && !Params["uuid"].IsNull()) {
        if (!Params["uuid"].IsString() || !core::Uuid::TryParse(*Params["uuid"].AsString(), ExplicitUuid) ||
            !ExplicitUuid.IsValid()) {
            return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
        }
    }

    AgentParamsReader Reader(Params);
    const std::string Name = Reader.ReadString("name");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    if (ExplicitUuid.IsValid() && WorldRef.FindEntityByUuid(ExplicitUuid).IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("an entity with uuid {} already exists; use entity_patch to change it", ExplicitUuid.ToString())
        );
    }

    if (Params.Contains("components") && !Params["components"].IsNull()) {
        if (core::Result<void> Valid =
                WorldRef
                    .ValidateEntityComponentsJson(world::EntityId{}, Params["components"], core::FieldFilter::Editable);
            !Valid) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Valid).error().Message);
        }
    }

    bool HasLookAt = false;
    core::WorldPosition64 TargetPosition{};
    if (Params.Contains("look_at") && !Params["look_at"].IsNull()) {
        core::Result<core::WorldPosition64> Parsed =
            core::FieldCodec<core::WorldPosition64>::FromJson(Params["look_at"]);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error().WithContext("look_at"));
        }
        TargetPosition = *Parsed;
        HasLookAt = true;
    }

    const core::Json* SpawnComponents =
        (Params.Contains("components") && !Params["components"].IsNull()) ? &Params["components"] : nullptr;
    if (core::Result<void> Parenting =
            ValidateTransformParenting(WorldRef, world::EntityId{}, SpawnComponents, HasLookAt);
        !Parenting) {
        return core::Fail(std::move(Parenting).error());
    }
    if (std::string RuleErrors = WorldRef.FindComponentRuleErrors(
            world::EntityId{},
            SpawnComponents != nullptr ? core::Json(*SpawnComponents) : core::Json{}
        );
        !RuleErrors.empty()) {
        return core::Fail(core::ErrorCode::Refused, std::move(RuleErrors));
    }

    const core::Uuid SpawnUuid = ExplicitUuid.IsValid() ? ExplicitUuid : core::Uuid::NewRandom();
    const world::EntityId Created = WorldRef.SpawnWithUuid(Name, SpawnUuid);
    if (!Created.IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("an entity with uuid {} already exists; use entity_patch to change it", SpawnUuid.ToString())
        );
    }

    if (Params.Contains("components") && !Params["components"].IsNull()) {
        if (core::Result<void> Applied =
                WorldRef.ApplyEntityComponentsJson(Created, Params["components"], core::FieldFilter::Editable);
            !Applied) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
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
    return WorldRef.SerializeEntity(Created, core::FieldFilter::All);
}

core::Result<core::Json> AgentDispatcher::HandleEntityDespawn(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const world::EntityId Target = *Resolved;
    const std::string DespawnedUuid = WorldRef.GetUuid(Target).ToString();
    core::Json DespawnedUuids = core::Json::MakeArray();
    for (const world::EntityId Member : WorldRef.CollectWithDescendants(Target)) {
        if (UndoJournal != nullptr) {
            UndoJournal->BeforeEntityDestroyed(WorldRef, Member);
        }
        TargetRuntime.GetSceneEdits().RecordDestroyed(WorldRef.GetUuid(Member));
        DespawnedUuids.PushBack(WorldRef.GetUuid(Member).ToString());
    }
    (void)WorldRef.Despawn(Target);
    return core::Json{
        {"uuid", DespawnedUuid},
        {"despawned_uuids", std::move(DespawnedUuids)},
    };
}

core::Result<core::Json> AgentDispatcher::HandleEntityPatch(const core::Json& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const world::EntityId Target = *Resolved;

    const bool HasSetName = Params.Contains("set_name") && !Params["set_name"].IsNull();
    AgentParamsReader Reader(Params);
    std::string NewName = HasSetName ? Reader.ReadString("set_name") : std::string{};
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    const core::Json* ComponentPatch = nullptr;
    if (Params.Contains("components") && !Params["components"].IsNull()) {
        ComponentPatch = &Params["components"];
    } else if (Params.Contains("set_components") && !Params["set_components"].IsNull()) {
        ComponentPatch = &Params["set_components"];
    }
    if (ComponentPatch != nullptr) {
        if (core::Result<void> Valid =
                WorldRef.ValidateEntityComponentsJson(Target, *ComponentPatch, core::FieldFilter::Editable);
            !Valid) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Valid).error().Message);
        }
    }

    std::vector<std::string> RemoveNames;
    if (Params.Contains("remove_components") && !Params["remove_components"].IsNull()) {
        for (const auto& Item : Params["remove_components"].Elements()) {  // A string array (tool schema).
            RemoveNames.push_back(*Item.AsString());
        }
    }
    if (core::Result<void> Removable = WorldRef.CheckComponentsRemovable(RemoveNames); !Removable) {
        return core::Fail(std::move(Removable).error());
    }

    bool HasLookAt = false;
    core::WorldPosition64 TargetPosition{};
    if (Params.Contains("look_at") && !Params["look_at"].IsNull()) {
        core::Result<core::WorldPosition64> Parsed =
            core::FieldCodec<core::WorldPosition64>::FromJson(Params["look_at"]);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error().WithContext("look_at"));
        }
        TargetPosition = *Parsed;
        HasLookAt = true;
    }

    if (core::Result<void> Parenting = ValidateTransformParenting(WorldRef, Target, ComponentPatch, HasLookAt);
        !Parenting) {
        return core::Fail(std::move(Parenting).error());
    }
    if (std::string RuleErrors = WorldRef.FindComponentRuleErrors(
            Target,
            ComponentPatch != nullptr ? core::Json(*ComponentPatch) : core::Json{},
            RemoveNames
        );
        !RuleErrors.empty()) {
        return core::Fail(core::ErrorCode::Refused, std::move(RuleErrors));
    }

    if (UndoJournal != nullptr) {
        RecordPatchForUndo(*UndoJournal, WorldRef, Target, HasSetName, ComponentPatch, RemoveNames, HasLookAt);
    }
    if (HasSetName) {
        auto& NameEntry = WorldRef.GetOrAdd<world::NameComponent>(Target);
        NameEntry.Name = std::move(NewName);
    }

    world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    const core::Uuid TargetUuid = WorldRef.GetUuid(Target);
    if (HasSetName) {
        SceneEdits.RecordName(WorldRef, Target);
    }

    if (ComponentPatch != nullptr) {
        if (core::Result<void> Applied = TargetRuntime.EditEntityComponents(Target, *ComponentPatch); !Applied) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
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
        if (core::Result<void> Removed = WorldRef.RemoveEntityComponentsByName(Target, RemoveNames); !Removed) {
            return core::Fail(core::ErrorCode::Refused, std::move(Removed).error().Message);
        }
        for (const std::string& ComponentName : RemoveNames) {
            SceneEdits.RecordComponentRemoved(TargetUuid, ComponentName);
        }
    }

    if (HasLookAt) {
        if (core::Result<void> Turned =
                TargetRuntime.EditEntityComponents(Target, LookAtRotationPatch(WorldRef, Target, TargetPosition));
            !Turned) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Turned).error().Message);
        }
        const std::array<std::string, 1> LookAtFields = {"rotation"};
        SceneEdits.RecordFields(WorldRef, Target, "Transform", LookAtFields);
    }

    core::Json Response = WorldRef.SerializeEntity(Target, core::FieldFilter::All);
    if (world::PrefabInstanceInfo Instance; world::FindPrefabInstanceOf(WorldRef, Target, Instance)) {
        Response["prefab_instance"] = core::Json{
            {"root_uuid", WorldRef.GetUuid(Instance.Root).ToString()},
            {"prefab", Instance.Prefab.GetPath()},
            {"live_instances", Instance.LiveInstanceCount},
        };
    }
    return Response;
}

const core::TypeDescriptor& WorldSendRequestParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<WorldSendRequestParams>("WorldSendRequestParams")
                                                       .Field("Type", &WorldSendRequestParams::Type)
                                                       .Required()
                                                       .Field("Fields", &WorldSendRequestParams::Fields)
                                                       .Describe("The request's fields")
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> AgentDispatcher::HandleWorldSendRequest(const WorldSendRequestParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string& TypeName = Params.Type;
    const core::Json& Fields = Params.Fields;
    if (core::Result<void> Sent = TargetRuntime.SendRequestJson(TypeName, Fields); !Sent) {
        const std::string& Error = Sent.error().Message;
        std::string Known;
        for (const core::TypeDescriptor* Description : WorldRef.GetRequestTypes()) {
            Known += Known.empty() ? Description->Name : ", " + Description->Name;
        }
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} (request types: {})", Error, Known));
    }
    return core::Json{{"sent", true}, {"type", TypeName}};
}

namespace {

core::Error WithKnownMessageTypes(const world::World& WorldRef, core::Error Failure) {
    std::string Known;
    for (const core::TypeDescriptor* Description : WorldRef.GetMessageTypes()) {
        Known += Known.empty() ? Description->Name : ", " + Description->Name;
    }
    Failure.Message = std::format("{} (message types: {})", Failure.Message, Known);
    return Failure;
}

}  // namespace

const core::TypeDescriptor& WorldReadMessagesParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<WorldReadMessagesParams>("WorldReadMessagesParams")
                                                       .Field("Type", &WorldReadMessagesParams::Type)
                                                       .Required()
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> AgentDispatcher::HandleWorldReadMessages(const WorldReadMessagesParams& Params) {
    const world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string& TypeName = Params.Type;
    core::Result<core::Json> Messages = WorldRef.ReadMessagesJson(TypeName);
    if (!Messages) {
        return core::Fail(WithKnownMessageTypes(WorldRef, std::move(Messages).error()));
    }
    return core::Json{{"type", TypeName}, {"messages", std::move(Messages).value()}};
}

}  // namespace plana::agent
