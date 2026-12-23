#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace plana::agent {

const core::TypeDescriptor& WorldQueryParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WorldQueryParams>()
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
            .Describe("false shows only uuid, name and tag")
            .Field("Components", &WorldQueryParams::Components)
            .Describe("Show only these components of the matched entities (left out: all of them)")
            .Field("Schemas", &WorldQueryParams::Schemas)
            .Describe("Names of the component, request or message types whose fields to describe")
            .Field("IncludeResources", &WorldQueryParams::IncludeResources)
            .Field("Limit", &WorldQueryParams::Limit)
            .Field("Offset", &WorldQueryParams::Offset)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EngineStateParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EngineStateParams>().Field("Subsystem", &EngineStateParams::Subsystem).Build();
    return Descriptor;
}

const core::TypeDescriptor& EntityTargetParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityTargetParams>()
                                                       .Field("Uuid", &EntityTargetParams::Uuid)
                                                       .Required()
                                                       .Describe("The entity's uuid; world_query finds it by name")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& LocalPointParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<LocalPointParams>()
                                                       .Field("Position", &LocalPointParams::Position)
                                                       .Required()
                                                       .Field("Rotation", &LocalPointParams::Rotation)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EntityLocalToWorldParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityLocalToWorldParams>()
                                                       .Field("Uuid", &EntityLocalToWorldParams::Uuid)
                                                       .Required()
                                                       .Field("Points", &EntityLocalToWorldParams::Points)
                                                       .Required()
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& EntitySpawnParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EntitySpawnParams>()
            .Field("Name", &EntitySpawnParams::Name)
            .Field("Uuid", &EntitySpawnParams::Uuid)
            .Describe("Empty picks a new random uuid")
            .Field("Primitive", &EntitySpawnParams::Primitive)
            .OneOf(asset::BuiltinPrimitiveMeshPaths)
            .Describe(
                "Built-in shape to draw and collide with, 1 m wide: adds "
                "Transform, Mesh and a fitting Collider (none on an entity with a "
                "parent); components changes their fields"
            )
            .Field("Components", &EntitySpawnParams::Components)
            .Field("LookAt", &EntitySpawnParams::LookAt)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EntityPatchParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntityPatchParams>()
                                                       .Field("Uuid", &EntityPatchParams::Uuid)
                                                       .Required()
                                                       .Field("SetName", &EntityPatchParams::SetName)
                                                       .Field("Components", &EntityPatchParams::Components)
                                                       .Describe(
                                                           "Fields to change by component name; a component the entity "
                                                           "does not have is added ({} adds it with its defaults)"
                                                       )
                                                       .Field("RemoveComponents", &EntityPatchParams::RemoveComponents)
                                                       .Describe("Names of the components to take off the entity")
                                                       .Field("LookAt", &EntityPatchParams::LookAt)
                                                       .Build();
    return Descriptor;
}

namespace {

[[nodiscard]] const core::TypeDescriptor* FindWorldType(const world::World& Source, std::string_view Name) {
    for (const std::vector<const core::TypeDescriptor*>& Types :
         {Source.GetRegisteredComponents(), Source.GetRequestTypes(), Source.GetMessageTypes()}) {
        const auto Found = std::ranges::find(Types, Name, &core::TypeDescriptor::Name);
        if (Found != Types.end()) {
            return *Found;
        }
    }
    return nullptr;
}

[[nodiscard]] core::Result<std::vector<const world::IComponentPool*>> FindPools(
    const world::World& Source,
    std::string_view ParameterName,
    const std::vector<std::string>& ComponentNames
) {
    std::vector<const world::IComponentPool*> Pools;
    for (const std::string& Name : ComponentNames) {
        const world::IComponentPool* const Pool = Source.FindPoolByName(Name);
        if (Pool == nullptr) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("{}: unknown component type '{}'", ParameterName, Name)
            );
        }
        Pools.push_back(Pool);
    }
    return Pools;
}

[[nodiscard]] core::Json KeepComponents(core::Json Entity, const std::vector<std::string>& Names) {
    core::Json Kept = core::Json::MakeObject();
    for (const std::string& Name : Names) {
        if (const core::Json* const Component = Entity["components"].Find(Name)) {
            Kept[Name] = *Component;
        }
    }
    Entity["components"] = std::move(Kept);
    return Entity;
}

}  // namespace

core::Result<core::Json> EditorCommandRegistry::HandleWorldQuery(const WorldQueryParams& Params) {
    const bool UiWorld = Params.World == "ui";
    const world::World* Target = UiWorld ? TargetRuntime.TryGetUiWorld() : &TargetRuntime.GetWorld();
    if (Target == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "this runtime has no UI (no graphics)");
    }
    const world::World& WorldRef = *Target;

    const std::string& ExactName = Params.Name;
    const std::string& NameContains = Params.NameContains;
    const std::string& ExactTag = Params.Tag;
    const std::string& UuidFilter = Params.Uuid;
    const bool IncludeResources = Params.IncludeResources;
    const auto Limit = static_cast<usize>(Params.Limit);
    const auto Offset = static_cast<usize>(Params.Offset);

    const core::Result<std::vector<const world::IComponentPool*>> Required =
        FindPools(WorldRef, "with_components", Params.WithComponents);
    const core::Result<std::vector<const world::IComponentPool*>> Excluded =
        FindPools(WorldRef, "without_components", Params.WithoutComponents);
    const core::Result<std::vector<const world::IComponentPool*>> Shown =
        FindPools(WorldRef, "components", Params.Components);
    for (const auto* const Pools : {&Required, &Excluded, &Shown}) {
        if (!*Pools) {
            return core::Fail(Pools->error());
        }
    }
    core::Json Schemas = core::Json::MakeObject();
    for (const std::string& TypeName : Params.Schemas) {
        const core::TypeDescriptor* const Description = FindWorldType(WorldRef, TypeName);
        if (Description == nullptr) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("schemas: no component, request or message type '{}'", TypeName)
            );
        }
        Schemas[TypeName] = Description->BuildJsonSchema();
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

        const auto HasEntity = [Entity](const world::IComponentPool* Pool) {
            return Pool->Contains(Entity);
        };
        if (!std::ranges::all_of(*Required, HasEntity) || std::ranges::any_of(*Excluded, HasEntity)) {
            continue;
        }

        if (MatchIndex >= Offset && MatchedEntities.Size() < Limit) {
            if (Params.IncludeComponents) {
                core::Json Values = WorldRef.SerializeEntity(Entity, core::FieldFilter::All);
                MatchedEntities.PushBack(
                    Params.Components.empty() ? std::move(Values) : KeepComponents(std::move(Values), Params.Components)
                );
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
            Resources[std::string(Slot.Name)] = WorldRef.TuningToJson(Slot.Name, core::FieldFilter::Saved);
        }
        const core::Json GameResources = WorldRef.SerializeGameResources(core::FieldFilter::All);
        for (const auto& [Name, Fields] : GameResources.Members()) {
            Resources[Name] = Fields;
        }
        Response["resources"] = std::move(Resources);
    }

    if (!Params.Schemas.empty()) {
        Response["schemas"] = std::move(Schemas);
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
    if (std::optional<core::Json> State = TargetRuntime.InspectEngineState(Target)) {
        return *std::move(State);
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

core::Result<core::Json> EditorCommandRegistry::HandleEntitySpawn(
    WorldEditor& Editor,
    const EntitySpawnParams& Params
) {
    const core::Uuid Id =
        Params.Uuid.empty() ? core::Uuid::NewRandom() : core::Uuid::Parse(Params.Uuid).value_or(core::Uuid{});
    if (!Id.IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)");
    }
    const core::Result<world::EntityId> Created =
        Editor.Spawn(Id, Params.Name, Params.Primitive, Params.Components, Params.LookAt);
    if (!Created) {
        return core::Fail(Created.error());
    }
    PLANA_LOG_INFO(
        "Spawned entity '{}' (uuid={}, alive={})",
        Params.Name.empty() ? "<unnamed>" : Params.Name,
        Id.ToString(),
        Editor.GetWorld().GetAliveEntityCount()
    );
    return Editor.GetWorld().SerializeEntity(*Created, core::FieldFilter::All);
}

core::Result<core::Json> EditorCommandRegistry::HandleEntityDuplicate(
    WorldEditor& Editor,
    const EntityTargetParams& Params
) {
    const world::World& WorldRef = Editor.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const core::Result<std::vector<world::EntityId>> Copies = Editor.Duplicate(*Resolved);
    if (!Copies) {
        return core::Fail(Copies.error());
    }
    core::Json EntityUuids = core::Json::MakeArray();
    for (const world::EntityId Copy : *Copies) {
        EntityUuids.PushBack(WorldRef.GetUuid(Copy).ToString());
    }
    core::Json Response = WorldRef.SerializeEntity(Copies->front(), core::FieldFilter::All);
    Response["entity_uuids"] = std::move(EntityUuids);
    return Response;
}

core::Result<core::Json> EditorCommandRegistry::HandleEntityDespawn(
    WorldEditor& Editor,
    const EntityTargetParams& Params
) {
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(Editor.GetWorld(), Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const std::string DespawnedUuid = Editor.GetWorld().GetUuid(*Resolved).ToString();
    const core::Result<std::vector<core::Uuid>> Removed = Editor.Despawn(*Resolved);
    if (!Removed) {
        return core::Fail(Removed.error());
    }
    core::Json DespawnedUuids = core::Json::MakeArray();
    for (const core::Uuid& Id : *Removed) {
        DespawnedUuids.PushBack(Id.ToString());
    }
    return core::Json{
        {"uuid", DespawnedUuid},
        {"despawned_uuids", std::move(DespawnedUuids)},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleEntityPatch(
    WorldEditor& Editor,
    const EntityPatchParams& Params
) {
    const world::World& WorldRef = Editor.GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const EntityChanges Changes{
        .Name = Params.SetName,
        .Components = Params.Components,
        .RemoveComponents = Params.RemoveComponents,
        .LookAt = Params.LookAt,
    };
    if (core::Result<void> Changed = Editor.Change(*Resolved, Changes); !Changed) {
        return core::Fail(std::move(Changed).error());
    }
    core::Json Response = WorldRef.SerializeEntity(*Resolved, core::FieldFilter::All);
    if (const auto Instance = world::FindPrefabInstanceOf(WorldRef, *Resolved)) {
        Response["prefab_instance"] = core::Json{
            {"root_uuid", WorldRef.GetUuid(Instance->Root).ToString()},
            {"prefab", Instance->Prefab.GetPath()},
            {"live_instances", Instance->LiveInstanceCount},
        };
    }
    return Response;
}

const core::TypeDescriptor& WorldSendRequestParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<WorldSendRequestParams>()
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
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WorldReadMessagesParams>().Field("Type", &WorldReadMessagesParams::Type).Required().Build();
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
