// Agent entity tools: world_query, engine_state, entity_inspect/spawn/despawn/patch, entity_local_to_world,
// world_send_request and world_read_messages.

#include <array>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/EditorCommandRegistry.h"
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
    UndoStep& Step,
    const world::World& SourceWorld,
    world::EntityId Target,
    bool ChangesName,
    const core::Json* ComponentPatch,
    const std::vector<std::string>& RemoveNames,
    bool HasLookAt
) {
    if (ChangesName) {
        Step.BeforeName(SourceWorld, Target);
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
            Step.BeforeComponentFields(SourceWorld, Target, ComponentName, Fields);
        }
    }
    for (const std::string& ComponentName : RemoveNames) {
        Step.BeforeComponentRemoved(SourceWorld, Target, ComponentName);
    }
    if (HasLookAt) {
        const std::array<std::string, 1> RotationField = {"rotation"};
        Step.BeforeComponentFields(SourceWorld, Target, "Transform", RotationField);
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

const core::TypeDescriptor& WorldQueryParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<WorldQueryParams>("WorldQueryParams")
                                                       .Field("World", &WorldQueryParams::World)
                                                       .OneOf({"game", "ui"})
                                                       .Field("WithComponents", &WorldQueryParams::WithComponents)
                                                       .Field("WithoutComponents", &WorldQueryParams::WithoutComponents)
                                                       .Field("Name", &WorldQueryParams::Name)
                                                       .Field("NameContains", &WorldQueryParams::NameContains)
                                                       .Field("Tag", &WorldQueryParams::Tag)
                                                       .Describe("Only entities whose Tag component is this")
                                                       .Field("Uuid", &WorldQueryParams::Uuid)
                                                       .Field("IncludeComponents", &WorldQueryParams::IncludeComponents)
                                                       .Field("IncludeSchemas", &WorldQueryParams::IncludeSchemas)
                                                       .Field("IncludeResources", &WorldQueryParams::IncludeResources)
                                                       .Field("Limit", &WorldQueryParams::Limit)
                                                       .Field("Offset", &WorldQueryParams::Offset)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EngineStateParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EngineStateParams>("EngineStateParams")
                                                       .Field("Subsystem", &EngineStateParams::Subsystem)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EntityTargetParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityTargetParams>("EntityTargetParams")
                                                       .Field("Uuid", &EntityTargetParams::Uuid)
                                                       .Required()
                                                       .Describe("The entity's uuid; world_query finds it by name")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& LocalPointParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<LocalPointParams>("LocalPointParams")
                                                       .Field("Position", &LocalPointParams::Position)
                                                       .Required()
                                                       .Field("Rotation", &LocalPointParams::Rotation)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EntityLocalToWorldParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EntityLocalToWorldParams>("EntityLocalToWorldParams")
            .Field("Uuid", &EntityLocalToWorldParams::Uuid)
            .Required()
            .Field("Points", &EntityLocalToWorldParams::Points)
            .Required()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EntitySpawnParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntitySpawnParams>("EntitySpawnParams")
                                                       .Field("Name", &EntitySpawnParams::Name)
                                                       .Field("Uuid", &EntitySpawnParams::Uuid)
                                                       .Describe("Empty picks a new random uuid")
                                                       .Field("Components", &EntitySpawnParams::Components)
                                                       .Field("LookAt", &EntitySpawnParams::LookAt)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EntityPatchParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityPatchParams>("EntityPatchParams")
                                                       .Field("Uuid", &EntityPatchParams::Uuid)
                                                       .Required()
                                                       .Field("SetName", &EntityPatchParams::SetName)
                                                       .Field("Components", &EntityPatchParams::Components)
                                                       .Field("RemoveComponents", &EntityPatchParams::RemoveComponents)
                                                       .Field("LookAt", &EntityPatchParams::LookAt)
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleWorldQuery(const WorldQueryParams& Params) {
    const bool UiWorld = Params.World == "ui";
    const world::World* Target = UiWorld ? TargetRuntime.TryGetUiWorld() : &TargetRuntime.GetWorld();
    if (Target == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "this runtime has no UI (no graphics)");
    }
    const world::World& WorldRef = *Target;

    const std::vector<std::string>& WithComponents = Params.WithComponents;
    const std::vector<std::string>& WithoutComponents = Params.WithoutComponents;
    const std::string& ExactName = Params.Name;
    const std::string& NameContains = Params.NameContains;
    const std::string& ExactTag = Params.Tag;
    const std::string& UuidFilter = Params.Uuid;
    const bool IncludeComponents = Params.IncludeComponents;
    const bool IncludeSchemas = Params.IncludeSchemas;
    const bool IncludeResources = Params.IncludeResources;
    const auto Limit = static_cast<usize>(Params.Limit);
    const auto Offset = static_cast<usize>(Params.Offset);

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

core::Result<core::Json> EditorCommandRegistry::HandleEngineState(const EngineStateParams& Params) {
    const std::string& Target = Params.Subsystem;

    if (Target == "all") {
        core::Json Response = TargetRuntime.Inspect();
        Response["agent"] = Inspect();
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

core::Result<core::Json> EditorCommandRegistry::HandleEntityInspect(const EntityTargetParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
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

core::Result<core::Json> EditorCommandRegistry::HandleEntityLocalToWorld(const EntityLocalToWorldParams& Params) {
    const world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    if (Params.Points.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "points needs at least one point");
    }
    const auto* Anchor = WorldRef.TryGet<world::GlobalTransformComponent>(*Resolved);
    if (Anchor == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "the anchor has no Transform, so there is no pose to place by");
    }
    const glm::dquat AnchorRotation{Anchor->Rotation};
    core::Json WorldPoints = core::Json::MakeArray();
    for (const LocalPointParams& Point : Params.Points) {
        const core::DVec3 LocalPosition{Point.Position.X, Point.Position.Y, Point.Position.Z};
        const core::Quat LocalRotation = Point.Rotation.value_or(core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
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

core::Result<core::Json> EditorCommandRegistry::HandleEntitySpawn(const EntitySpawnParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();

    core::Uuid ExplicitUuid{};
    if (!Params.Uuid.empty() && (!core::Uuid::TryParse(Params.Uuid, ExplicitUuid) || !ExplicitUuid.IsValid())) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
    }
    const std::string& Name = Params.Name;
    const core::Json* SpawnComponents = Params.Components.IsNull() ? nullptr : &Params.Components;

    if (ExplicitUuid.IsValid() && WorldRef.FindEntityByUuid(ExplicitUuid).IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("an entity with uuid {} already exists; use entity_patch to change it", ExplicitUuid.ToString())
        );
    }

    if (SpawnComponents != nullptr) {
        if (core::Result<void> Valid =
                WorldRef.ValidateEntityComponentsJson(world::EntityId{}, *SpawnComponents, core::FieldFilter::Editable);
            !Valid) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Valid).error().Message);
        }
    }

    const bool HasLookAt = Params.LookAt.has_value();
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

    if (SpawnComponents != nullptr) {
        if (core::Result<void> Applied =
                WorldRef.ApplyEntityComponentsJson(Created, *SpawnComponents, core::FieldFilter::Editable);
            !Applied) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
        }
    }

    if (HasLookAt) {
        auto& Transform = WorldRef.GetOrAdd<world::TransformComponent>(Created);
        Transform.SetLookAt(*Params.LookAt);
    }

    WorldRef.SyncTransforms();
    RecordUndoStep().BeforeEntitySpawned(SpawnUuid);
    TargetRuntime.GetSceneEdits().RecordSpawn(WorldRef, Created);
    PLANA_LOG_INFO(
        "Spawned entity '{}' (uuid={}, alive={})",
        Name.empty() ? "<unnamed>" : Name,
        WorldRef.GetUuid(Created).ToString(),
        WorldRef.GetAliveEntityCount()
    );
    return WorldRef.SerializeEntity(Created, core::FieldFilter::All);
}

core::Result<core::Json> EditorCommandRegistry::HandleEntityDuplicate(const EntityTargetParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    core::Result<std::vector<world::EntityId>> Copies = world::DuplicateEntity(WorldRef, *Resolved);
    if (!Copies) {
        return core::Fail(std::move(Copies).error());
    }
    UndoStep& Step = RecordUndoStep();
    core::Json EntityUuids = core::Json::MakeArray();
    for (const world::EntityId Copy : *Copies) {
        Step.BeforeEntitySpawned(WorldRef.GetUuid(Copy));
        EntityUuids.PushBack(WorldRef.GetUuid(Copy).ToString());
        if (!world::IsPrefabInstanceMember(WorldRef, Copy)) {
            TargetRuntime.GetSceneEdits().RecordSpawn(WorldRef, Copy);  // a scene names only the root of an instance
        }
    }
    core::Json Response = WorldRef.SerializeEntity(Copies->front(), core::FieldFilter::All);
    Response["entity_uuids"] = std::move(EntityUuids);
    return Response;
}

core::Result<core::Json> EditorCommandRegistry::HandleEntityDespawn(const EntityTargetParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const world::EntityId Target = *Resolved;
    const std::string DespawnedUuid = WorldRef.GetUuid(Target).ToString();
    core::Json DespawnedUuids = core::Json::MakeArray();
    const std::vector<world::EntityId> Members = WorldRef.CollectWithDescendants(Target);
    for (const world::EntityId Member : Members) {
        if (core::Result<void> Free = CheckNotHeld(Member); !Free) {
            return core::Fail(std::move(Free).error());
        }
    }
    UndoStep& Step = RecordUndoStep();
    for (const world::EntityId Member : Members) {
        Step.BeforeEntityDestroyed(WorldRef, Member);
        TargetRuntime.GetSceneEdits().RecordDestroyed(WorldRef.GetUuid(Member));
        DespawnedUuids.PushBack(WorldRef.GetUuid(Member).ToString());
    }
    (void)WorldRef.Despawn(Target);
    return core::Json{
        {"uuid", DespawnedUuid},
        {"despawned_uuids", std::move(DespawnedUuids)},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleEntityPatch(const EntityPatchParams& Params) {
    world::World& WorldRef = TargetRuntime.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const world::EntityId Target = *Resolved;
    if (core::Result<void> Free = CheckNotHeld(Target); !Free) {
        return core::Fail(std::move(Free).error());
    }

    const bool HasSetName = Params.SetName.has_value();
    const core::Json* ComponentPatch = Params.Components.IsNull() ? nullptr : &Params.Components;
    if (ComponentPatch != nullptr) {
        if (core::Result<void> Valid =
                WorldRef.ValidateEntityComponentsJson(Target, *ComponentPatch, core::FieldFilter::Editable);
            !Valid) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Valid).error().Message);
        }
    }

    const std::vector<std::string>& RemoveNames = Params.RemoveComponents;
    if (core::Result<void> Removable = WorldRef.CheckComponentsRemovable(RemoveNames); !Removable) {
        return core::Fail(std::move(Removable).error());
    }

    const bool HasLookAt = Params.LookAt.has_value();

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

    RecordPatchForUndo(RecordUndoStep(), WorldRef, Target, HasSetName, ComponentPatch, RemoveNames, HasLookAt);
    if (HasSetName) {
        auto& NameEntry = WorldRef.GetOrAdd<world::NameComponent>(Target);
        NameEntry.Name = *Params.SetName;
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
                TargetRuntime.EditEntityComponents(Target, LookAtRotationPatch(WorldRef, Target, *Params.LookAt));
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

core::Result<core::Json> EditorCommandRegistry::HandleWorldSendRequest(const WorldSendRequestParams& Params) {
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

core::Result<core::Json> EditorCommandRegistry::HandleWorldReadMessages(const WorldReadMessagesParams& Params) {
    const world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string& TypeName = Params.Type;
    core::Result<core::Json> Messages = WorldRef.ReadMessagesJson(TypeName);
    if (!Messages) {
        return core::Fail(WithKnownMessageTypes(WorldRef, std::move(Messages).error()));
    }
    return core::Json{{"type", TypeName}, {"messages", std::move(Messages).value()}};
}

}  // namespace plana::agent
