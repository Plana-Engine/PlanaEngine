#include <algorithm>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "EntityLinkNames.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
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
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EntitySpawnParams>()
                                                       .Field("Name", &EntitySpawnParams::Name)
                                                       .Field("Uuid", &EntitySpawnParams::Uuid)
                                                       .Describe("Empty picks a new random uuid")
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

[[nodiscard]] std::string_view NameOf(const world::World& Source, world::EntityId Entity) {
    const auto* const Name = Source.TryGet<world::NameComponent>(Entity);
    return Name != nullptr ? std::string_view(Name->Name) : std::string_view{};
}

[[nodiscard]] std::string_view TagOf(const world::World& Source, world::EntityId Entity) {
    const auto* const Tag = Source.TryGet<world::TagComponent>(Entity);
    return Tag != nullptr ? std::string_view(Tag->Tag) : std::string_view{};
}

[[nodiscard]] const core::TypeDescriptor* FindType(
    const std::vector<const core::TypeDescriptor*>& Types,
    std::string_view Name
) {
    const auto Found = std::ranges::find(Types, Name, &core::TypeDescriptor::Name);
    return Found != Types.end() ? *Found : nullptr;
}

[[nodiscard]] std::string ListTypeNames(const std::vector<const core::TypeDescriptor*>& Types) {
    std::string Names;
    for (const core::TypeDescriptor* const Type : Types) {
        Names += Names.empty() ? Type->Name : ", " + Type->Name;
    }
    return Names;
}

[[nodiscard]] const core::TypeDescriptor* FindWorldType(const world::World& Source, std::string_view Name) {
    for (const std::vector<const core::TypeDescriptor*>& Types :
         {Source.GetRegisteredComponents(), Source.GetRequestTypes(), Source.GetMessageTypes()}) {
        if (const core::TypeDescriptor* const Found = FindType(Types, Name)) {
            return Found;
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

struct EntityFilter {
    const WorldQueryParams& Params;
    std::vector<const world::IComponentPool*> Required;
    std::vector<const world::IComponentPool*> Excluded;

    [[nodiscard]] bool Matches(const world::World& Source, world::EntityId Entity) const {
        const auto HasEntity = [Entity](const world::IComponentPool* Pool) {
            return Pool->Contains(Entity);
        };
        const std::string_view Name = NameOf(Source, Entity);
        return (Params.Uuid.empty() || Source.GetUuid(Entity).ToString() == Params.Uuid) &&
            (Params.Name.empty() || Name == Params.Name) && Name.contains(Params.NameContains) &&
            (Params.Tag.empty() || TagOf(Source, Entity) == Params.Tag) && std::ranges::all_of(Required, HasEntity) &&
            std::ranges::none_of(Excluded, HasEntity);
    }
};

[[nodiscard]] core::Json DescribeMatch(
    const world::World& Source,
    world::EntityId Entity,
    const WorldQueryParams& Params
) {
    if (!Params.IncludeComponents) {
        return core::Json{
            {"uuid", Source.GetUuid(Entity).ToString()},
            {"name", std::string(NameOf(Source, Entity))},
            {"tag", std::string(TagOf(Source, Entity))},
        };
    }
    core::Json Values = DescribeEntity(Source, Entity);
    return Params.Components.empty() ? Values : KeepComponents(std::move(Values), Params.Components);
}

[[nodiscard]] core::Result<core::Json> BuildSchemas(
    const world::World& Source,
    const std::vector<std::string>& TypeNames
) {
    core::Json Schemas = core::Json::MakeObject();
    for (const std::string& TypeName : TypeNames) {
        const core::TypeDescriptor* const Description = FindWorldType(Source, TypeName);
        if (Description == nullptr) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("schemas: no component, request or message type '{}'", TypeName)
            );
        }
        Schemas[TypeName] = Description->BuildJsonSchema();
    }
    return Schemas;
}

[[nodiscard]] core::Json DescribeResources(const world::World& Source) {
    core::Json Resources = core::Json::MakeObject();
    for (const world::TuningSlot& Slot : Source.GetTunings()) {
        Resources[std::string(Slot.Name)] = Source.TuningToJson(Slot.Name, core::FieldFilter::Saved);
    }
    for (const world::GameResourceSlot& Slot : Source.GetGameResources()) {
        core::Json Fields = Slot.Descriptor->ToJson(Slot.Find(Source), core::FieldFilter::All);
        ShowEntityLinks(Source, *Slot.Descriptor, Fields);
        Resources[Slot.Descriptor->Name] = std::move(Fields);
    }
    return Resources;
}

}  // namespace

core::Result<core::Json> EditorCommandRegistry::HandleWorldQuery(const WorldQueryParams& Params) {
    const world::World* const Source = Params.World == "ui" ? TargetRuntime.TryGetUiWorld() : &TargetRuntime.GetWorld();
    if (Source == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "this runtime has no UI (no graphics)");
    }
    core::Result<std::vector<const world::IComponentPool*>> Required =
        FindPools(*Source, "with_components", Params.WithComponents);
    if (!Required) {
        return core::Fail(std::move(Required).error());
    }
    core::Result<std::vector<const world::IComponentPool*>> Excluded =
        FindPools(*Source, "without_components", Params.WithoutComponents);
    if (!Excluded) {
        return core::Fail(std::move(Excluded).error());
    }
    if (auto Shown = FindPools(*Source, "components", Params.Components); !Shown) {
        return core::Fail(std::move(Shown).error());
    }
    core::Result<core::Json> Schemas = BuildSchemas(*Source, Params.Schemas);
    if (!Schemas) {
        return core::Fail(std::move(Schemas).error());
    }

    const EntityFilter Filter{.Params = Params, .Required = *std::move(Required), .Excluded = *std::move(Excluded)};
    std::vector<world::EntityId> Matched = Source->GetAliveEntitiesSorted();
    const usize AliveCount = Matched.size();
    std::erase_if(Matched, [&](world::EntityId Entity) {
        return !Filter.Matches(*Source, Entity);
    });
    core::Json Entities = core::Json::MakeArray();
    for (const world::EntityId Entity : Matched | std::views::drop(Params.Offset) | std::views::take(Params.Limit)) {
        Entities.PushBack(DescribeMatch(*Source, Entity, Params));
    }

    core::Json Response{
        {"scene_name", Source->GetSceneName()},
        {"total_alive", AliveCount},
        {"matched_count", Matched.size()},
        {"entities", std::move(Entities)},
    };
    if (Params.IncludeResources) {
        Response["resources"] = DescribeResources(*Source);
    }
    if (!Params.Schemas.empty()) {
        Response["schemas"] = *std::move(Schemas);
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
    core::Json Response{
        {"uuid", WorldRef.GetUuid(TargetEntity).ToString()},
        {"name", std::string(NameOf(WorldRef, TargetEntity))},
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
    core::Result<core::Json> Components = ReadComponentLinks(Editor.GetWorld(), Params.Components);
    if (!Components) {
        return core::Fail(std::move(Components).error());
    }
    const core::Result<world::EntityId> Created = Editor.Spawn(Id, Params.Name, *Components, Params.LookAt);
    if (!Created) {
        return core::Fail(Created.error());
    }
    PLANA_LOG_INFO(
        "Spawned entity '{}' (uuid={}, alive={})",
        Params.Name.empty() ? "<unnamed>" : Params.Name,
        Id.ToString(),
        Editor.GetWorld().GetAliveEntityCount()
    );
    return DescribeEntity(Editor.GetWorld(), *Created);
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
    core::Json Response = DescribeEntity(WorldRef, Copies->front());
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
    core::Result<core::Json> Components = ReadComponentLinks(WorldRef, Params.Components);
    if (!Components) {
        return core::Fail(std::move(Components).error());
    }
    const EntityChanges Changes{
        .Name = Params.SetName,
        .Components = *std::move(Components),
        .RemoveComponents = Params.RemoveComponents,
        .LookAt = Params.LookAt,
    };
    if (core::Result<void> Changed = Editor.Change(*Resolved, Changes); !Changed) {
        return core::Fail(std::move(Changed).error());
    }
    core::Json Response = DescribeEntity(WorldRef, *Resolved);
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
    const core::TypeDescriptor* const Type = FindType(WorldRef.GetRequestTypes(), TypeName);
    if (Type == nullptr) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "Unknown request type '{}' (request types: {})",
                TypeName,
                ListTypeNames(WorldRef.GetRequestTypes())
            )
        );
    }
    core::Result<core::Json> Fields = ReadEntityLinks(WorldRef, *Type, Params.Fields);
    if (!Fields) {
        return core::Fail(std::move(Fields).error());
    }
    if (core::Result<void> Sent = TargetRuntime.SendRecordedRequest(TypeName, *Fields); !Sent) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Sent).error().Message);
    }
    return core::Json{{"sent", true}, {"type", TypeName}};
}

const core::TypeDescriptor& WorldReadMessagesParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WorldReadMessagesParams>().Field("Type", &WorldReadMessagesParams::Type).Required().Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleWorldReadMessages(const WorldReadMessagesParams& Params) {
    const world::World& WorldRef = TargetRuntime.GetWorld();
    const std::string& TypeName = Params.Type;
    const core::TypeDescriptor* const Type = FindType(WorldRef.GetMessageTypes(), TypeName);
    if (Type == nullptr) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "Unknown message type '{}' (message types: {})",
                TypeName,
                ListTypeNames(WorldRef.GetMessageTypes())
            )
        );
    }
    core::Result<core::Json> Messages = WorldRef.ReadMessagesJson(TypeName);
    if (!Messages) {
        return core::Fail(std::move(Messages).error());
    }
    for (core::Json& Fields : Messages->Elements()) {
        ShowEntityLinks(WorldRef, *Type, Fields);
    }
    return core::Json{{"type", TypeName}, {"messages", std::move(Messages).value()}};
}

}  // namespace plana::agent
