#include "EntityLinkNames.h"

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/EntityLinks.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr usize MaxListedEntities = 8;

void ExpandEntityLink(const world::World& Source, core::Json& Slot) {
    const core::Result<core::Uuid> Linked = core::FieldCodec<core::Uuid>::FromJson(Slot);
    if (!Linked || !Linked->IsValid()) {
        Slot = nullptr;
        return;
    }
    core::Json Shown{{"uuid", Linked->ToString()}};
    if (const world::EntityId Entity = Source.FindEntityByUuid(*Linked); Entity.IsValid()) {
        const auto* const Name = Source.TryGet<world::NameComponent>(Entity);
        Shown["name"] = Name != nullptr ? Name->Name : std::string{};
    } else {
        Shown["missing"] = true;
    }
    Slot = std::move(Shown);
}

[[nodiscard]] core::Result<core::Uuid> FindOnlyEntityNamed(const world::World& Source, std::string_view Name) {
    core::Uuid Found{};
    std::string Listed;
    usize Count = 0;
    for (const world::EntityId Entity : Source.GetAliveEntitiesSorted()) {
        const auto* const EntityName = Source.TryGet<world::NameComponent>(Entity);
        if (EntityName == nullptr || EntityName->Name != Name) {
            continue;
        }
        Found = Source.GetUuid(Entity);
        if (Count < MaxListedEntities) {
            Listed += (Count == 0 ? "" : ", ") + Found.ToString();
        }
        ++Count;
    }
    if (Count == 0) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "'{}' is neither a uuid nor the name of an entity (world_query name_contains finds names)",
                Name
            )
        );
    }
    if (Count > 1) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "{} entities are named '{}'; give the uuid of one: {}{}",
                Count,
                Name,
                Listed,
                Count > MaxListedEntities ? ", ..." : ""
            )
        );
    }
    return Found;
}

// Turns the link in Slot into the uuid text the World reads, and leaves the first failure in OutError.
void ReadLinkSlot(
    const world::World& Source,
    std::string_view Label,
    core::Json& Slot,
    std::optional<core::Error>& OutError
) {
    if (OutError.has_value()) {
        return;
    }
    core::Result<core::Uuid> Linked = ResolveEntityLink(Source, Slot);
    if (!Linked) {
        OutError = std::move(Linked).error().WithContext(Label);
        return;
    }
    Slot = Linked->ToString();
}

}  // namespace

void ExpandEntityLinks(const world::World& Source, const core::TypeDescriptor& Type, core::Json& Fields) {
    world::ForEachEntityLinkOf(Type, Fields, [&](std::string_view, core::Json& Slot) {
        ExpandEntityLink(Source, Slot);
    });
}

core::Json DescribeEntity(const world::World& Source, world::EntityId Entity) {
    core::Json Described = Source.SerializeEntity(Entity, core::FieldFilter::All);
    world::ForEachEntityLink(
        Source,
        Described["components"],
        [&](std::string_view, std::string_view, core::Json& Slot) {
            ExpandEntityLink(Source, Slot);
        }
    );
    return Described;
}

core::Result<core::Uuid> ResolveEntityLink(const world::World& Source, const core::Json& Asked) {
    if (Asked.IsNull()) {
        return core::Uuid{};
    }
    const core::Json& Target = Asked.IsObject() ? Asked["uuid"] : Asked;
    const std::string* const Text = Target.AsString();
    if (Text == nullptr) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "expected an entity: its name, its uuid, {uuid} as world_query shows it, or null for none"
        );
    }
    if (const std::optional<core::Uuid> Id = core::Uuid::Parse(*Text)) {
        return *Id;
    }
    return FindOnlyEntityNamed(Source, *Text);
}

core::Result<core::Json> ResolveEntityLinks(
    const world::World& Source,
    const core::TypeDescriptor& Type,
    core::Json Fields
) {
    std::optional<core::Error> Error;
    world::ForEachEntityLinkOf(Type, Fields, [&](std::string_view FieldLabel, core::Json& Slot) {
        ReadLinkSlot(Source, FieldLabel, Slot, Error);
    });
    if (Error.has_value()) {
        return core::Fail(*std::move(Error));
    }
    return Fields;
}

core::Result<core::Json> ReadComponentLinks(const world::World& Source, core::Json Components) {
    std::optional<core::Error> Error;
    world::ForEachEntityLink(
        Source,
        Components,
        [&](std::string_view ComponentName, std::string_view FieldLabel, core::Json& Slot) {
            ReadLinkSlot(Source, std::format("{}.{}", ComponentName, FieldLabel), Slot, Error);
        }
    );
    if (Error.has_value()) {
        return core::Fail(*std::move(Error));
    }
    return Components;
}

}  // namespace plana::agent
