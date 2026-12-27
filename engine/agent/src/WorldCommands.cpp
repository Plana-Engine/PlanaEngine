#include <algorithm>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "EntityLinkNames.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/UnknownName.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::agent {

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

struct WorldQueryParams {
    std::string World = "game";
    std::vector<std::string> WithComponents;
    std::vector<std::string> WithoutComponents;
    std::string Name;
    std::string NameContains;
    std::string Tag;
    std::string Uuid;
    std::vector<std::string> ShowComponents{"all"};
    std::vector<std::string> Schemas;
    bool IncludeResources = false;
    u64 Limit = 10000;
    u64 Offset = 0;

    [[nodiscard]] bool ShowsAllComponents() const {
        return ShowComponents == std::vector<std::string>{"all"};
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<WorldQueryParams>()
                .Field("World", &WorldQueryParams::World)
                .OneOf({"game", "ui"})
                .Describe("ui: the entities of the open UI screens")
                .Field("WithComponents", &WorldQueryParams::WithComponents)
                .Describe("Only entities that have all of these")
                .Field("WithoutComponents", &WorldQueryParams::WithoutComponents)
                .Describe("Only entities that have none of these")
                .Field("Name", &WorldQueryParams::Name)
                .Describe("Only entities with exactly this name")
                .Field("NameContains", &WorldQueryParams::NameContains)
                .Describe("Only entities whose name holds this text, upper and lower case as written")
                .Field("Tag", &WorldQueryParams::Tag)
                .Describe("Only entities whose Tag component is this")
                .Field("Uuid", &WorldQueryParams::Uuid)
                .Describe("Only the entity with this uuid")
                .Field("ShowComponents", &WorldQueryParams::ShowComponents)
                .Describe("Show only these components of the matched entities; [] shows only uuid, name and tag")
                .Field("Schemas", &WorldQueryParams::Schemas)
                .Describe("Names of the component, request or message types whose fields to describe")
                .Field("IncludeResources", &WorldQueryParams::IncludeResources)
                .Describe("true adds every tuning domain and game resource")
                .Field("Limit", &WorldQueryParams::Limit)
                .Describe("Most entities to list; 0 lists none")
                .Field("Offset", &WorldQueryParams::Offset)
                .Describe("Skip this many matched entities first")
                .Build();
        return Descriptor;
    }
};

struct EngineStateParams {
    std::string Subsystem = "runtime";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<EngineStateParams>()
                                                           .Field("Subsystem", &EngineStateParams::Subsystem)
                                                           .Describe("The part to read")
                                                           .Build();
        return Descriptor;
    }
};

struct WorldSendRequestParams {
    std::string Type;
    core::Json Fields = core::Json::MakeObject();

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<WorldSendRequestParams>()
                                                           .Field("Type", &WorldSendRequestParams::Type)
                                                           .Required()
                                                           .Describe("The request type to send")
                                                           .Field("Fields", &WorldSendRequestParams::Fields)
                                                           .Describe("The request's fields")
                                                           .Build();
        return Descriptor;
    }
};

struct WorldReadMessagesParams {
    std::string Type;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<WorldReadMessagesParams>()
                                                           .Field("Type", &WorldReadMessagesParams::Type)
                                                           .Required()
                                                           .Describe("The message type to read")
                                                           .Build();
        return Descriptor;
    }
};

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
    if (Params.ShowComponents.empty()) {
        return core::Json{
            {"uuid", Source.GetUuid(Entity).ToString()},
            {"name", std::string(NameOf(Source, Entity))},
            {"tag", std::string(TagOf(Source, Entity))},
        };
    }
    core::Json Values = DescribeEntity(Source, Entity);
    return Params.ShowsAllComponents() ? Values : KeepComponents(std::move(Values), Params.ShowComponents);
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
        ExpandEntityLinks(Source, *Slot.Descriptor, Fields);
        Resources[Slot.Descriptor->Name] = std::move(Fields);
    }
    return Resources;
}

core::Result<core::Json> HandleWorldQuery(EditorCommandRegistry& Commands, const WorldQueryParams& Params) {
    const world::World* const Source =
        Params.World == "ui" ? Commands.GetRuntime().TryGetUiWorld() : &Commands.GetRuntime().GetWorld();
    if (Source == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "this runtime has not started its UI");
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
    if (!Params.ShowsAllComponents()) {
        if (auto Shown = FindPools(*Source, "show_components", Params.ShowComponents); !Shown) {
            return core::Fail(std::move(Shown).error());
        }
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

core::Result<core::Json> HandleEngineState(EditorCommandRegistry& Commands, const EngineStateParams& Params) {
    const std::string& Target = Params.Subsystem;

    if (Target == "all") {
        core::Json Response = Commands.GetRuntime().Inspect();
        Response["agent"] = Commands.Inspect();
        return Response;
    }
    if (Target == "agent") {
        return Commands.Inspect();
    }
    if (std::optional<core::Json> State = Commands.GetRuntime().InspectSubsystem(Target)) {
        return *std::move(State);
    }

    std::vector<std::string_view> Known{"all", "agent"};
    std::ranges::copy(runtime::Runtime::GetSubsystemNames(), std::back_inserter(Known));
    return core::Fail(core::ErrorCode::InvalidData, core::DescribeUnknownName("subsystem", Target, Known));
}

core::Result<core::Json> HandleEntityInspect(EditorCommandRegistry& Commands, const EntityTargetParams& Params) {
    world::World& WorldRef = Commands.GetRuntime().GetWorld();
    const core::Result<world::EntityId> Resolved = ResolveTargetEntity(WorldRef, Params.Uuid);
    if (!Resolved) {
        return core::Fail(Resolved.error());
    }
    const world::EntityId TargetEntity = *Resolved;
    core::Json Response{
        {"uuid", WorldRef.GetUuid(TargetEntity).ToString()},
        {"name", std::string(NameOf(WorldRef, TargetEntity))},
    };
    const core::Json EngineState = Commands.GetRuntime().InspectEntityEngineState(TargetEntity);
    for (const auto& [Key, Value] : EngineState.Members()) {
        Response[Key] = Value;
    }
    return Response;
}

core::Result<core::Json> HandleWorldSendRequest(EditorCommandRegistry& Commands, const WorldSendRequestParams& Params) {
    world::World& WorldRef = Commands.GetRuntime().GetWorld();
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
    core::Result<core::Json> Fields = ResolveEntityLinks(WorldRef, *Type, Params.Fields);
    if (!Fields) {
        return core::Fail(std::move(Fields).error());
    }
    if (core::Result<void> Sent = Commands.GetRuntime().SendRecordedRequest(TypeName, *Fields); !Sent) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Sent).error().Message);
    }
    return core::Json{{"sent", true}, {"type", TypeName}};
}

core::Result<core::Json> HandleWorldReadMessages(
    EditorCommandRegistry& Commands,
    const WorldReadMessagesParams& Params
) {
    const world::World& WorldRef = Commands.GetRuntime().GetWorld();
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
        ExpandEntityLinks(WorldRef, *Type, Fields);
    }
    return core::Json{{"type", TypeName}, {"messages", std::move(Messages).value()}};
}

[[nodiscard]] core::Json NamesSchema(const std::vector<const core::TypeDescriptor*>& Types) {
    core::Json Names = core::Json::MakeArray();
    for (const core::TypeDescriptor* Type : Types) {
        Names.PushBack(Type->Name);
    }
    return core::Json{{"type", "string"}, {"enum", std::move(Names)}};
}

}  // namespace

std::vector<EditorCommand> ListWorldCommands(const world::World& SourceWorld) {
    core::Json EngineStateTargets = core::Json::MakeArray({"all", "agent"});
    for (const std::string_view Name : runtime::Runtime::GetSubsystemNames()) {
        EngineStateTargets.PushBack(Name);
    }
    return {
        MakeCommand<EditorCommandKind::Query, &HandleWorldQuery>(
            "world_query",
            "The one way to read the World: alive entities and their component values (filters, "
            "limit/offset; limit 0 lists none), include_resources for every World resource (tunings "
            "by tuning_patch domain, game resources by type name), schemas [\"PointLight\"] for the "
            "fields of component, request and message types. Pass show_components when you need only some: every "
            "component of every entity is a very long answer. A field that links to an entity shows {uuid, name}, "
            "{uuid, missing: true} when that entity is gone, or null; every tool that sets one takes the "
            "entity's name, its uuid when several share the name, or null. Engine internals outside the World are "
            "engine_state, one "
            "entity's engine internals entity_inspect, timings perf_inspect. world \"ui\" reads the UI "
            "world instead: the open screens' entities, NodeRuntime their boxes in display pixels, "
            "InteractionRuntime their button states (screens and focus: engine_state ui)"
        ),
        MakeCommand<EditorCommandKind::Query, &HandleEngineState>(
            "engine_state",
            "Engine internals that are not World data, by part: 'runtime' (default) is the run itself (paused, "
            "game_paused, play speed, rewind, frame counts), 'all' every part (very long); GPU, assets, jobs, "
            "physics and animation caches, the schedule ('systems'), the input resolved last frame, the "
            "audio device and clock, the World's storage counts ('world'). 'game' is the running game module, "
            "its scene match and the game state it is in; 'ui' the open UI screens (bottom first, input mode, "
            "cancel action) and the focused button; 'hot_reload' the changed files that failed to load or "
            "cook and why, and what cooks now. Entities, components and resources (tunings, game "
            "values, SequencePlayer and SequencePlayerRuntime) are world_query; one entity's engine internals "
            "entity_inspect; timings perf_inspect",
            WithPropertySchema(
                EngineStateParams::DescribeType(),
                "subsystem",
                {{"type", "string"}, {"enum", EngineStateTargets}}
            )
        ),
        MakeCommand<EditorCommandKind::Query, &HandleEntityInspect>(
            "entity_inspect",
            "One entity's engine internals: physics (Jolt "
            "body/character/ragdoll) and anim (graph, blend space, IK, retarget, morphs). Its component "
            "values are world_query {uuid}"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleWorldSendRequest>(
            "world_send_request",
            "Send a one-shot command to an engine system, the same request game code sends with "
            "World::SendRequest (start a roll: type AnimationActionRequest, fields {target: \"Hero\", "
            "state_name: \"Rolling\"}). The next tick's consumer takes it; nothing is saved to the scene. "
            "world_query schemas [<type>] describes a request's fields",
            WithPropertySchema(
                WorldSendRequestParams::DescribeType(),
                "type",
                NamesSchema(SourceWorld.GetRequestTypes())
            )
        ),
        MakeCommand<EditorCommandKind::Query, &HandleWorldReadMessages>(
            "world_read_messages",
            "Read what happened in the last tick: the messages of one type that engine and game systems wrote "
            "(type CollisionMessage: contacts and trigger overlaps; AnimationNotifyMessage: footsteps). Step "
            "with sim_step, then read; each tick starts empty. world_query schemas [<type>] describes a "
            "message's fields",
            WithPropertySchema(
                WorldReadMessagesParams::DescribeType(),
                "type",
                NamesSchema(SourceWorld.GetMessageTypes())
            )
        ),
    };
}

}  // namespace plana::agent
