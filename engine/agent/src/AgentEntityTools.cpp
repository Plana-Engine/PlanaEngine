// Agent entity tools: world_query, subsystem_inspect, entity_inspect/spawn/despawn/patch and world_send_request.

#include <array>
#include <format>
#include <string>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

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

}  // namespace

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

}  // namespace plana::agent
