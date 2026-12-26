#include "plana/world/WorldDifference.h"

#include <format>
#include <string>
#include <utility>
#include <vector>

#include "ChangedFields.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

struct ComponentsPatch {
    core::Json Changed = core::Json::MakeObject();
    std::vector<std::string> Removed;
};

[[nodiscard]] ComponentsPatch FindPatch(const World& Registry, const core::Json& Old, const core::Json& New) {
    ComponentsPatch Patch;
    for (const auto& [Name, Fields] : New.Members()) {
        const core::Json* const OldFields = Old.Find(Name);
        core::Json Changed = OldFields != nullptr ? FindChangedFields(Registry, Name, *OldFields, Fields) : Fields;
        if (OldFields == nullptr || !Changed.IsEmpty()) {
            Patch.Changed[Name] = std::move(Changed);
        }
    }
    for (const auto& [Name, Fields] : Old.Members()) {
        if (!New.Contains(Name)) {
            Patch.Removed.push_back(Name);
        }
    }
    return Patch;
}

}  // namespace

core::Result<std::vector<EntityId>> ApplyWorldDifference(World& Live, const World& From, const World& To) {
    const auto IsIn = [](const World& Scene, const core::Uuid& Id) {
        return Scene.IsAlive(Scene.FindEntityByUuid(Id));
    };
    // All of them first: a new entity can hang under another one.
    for (const EntityId Added : To.GetAliveEntitiesSorted()) {
        const core::Uuid Id = To.GetUuid(Added);
        if (!IsIn(From, Id) && !IsIn(Live, Id)) {
            const auto* const Name = To.TryGet<NameComponent>(Added);
            if (!Live.SpawnWithUuid(Name != nullptr ? Name->Name : std::string{}, Id).IsValid()) {
                return core::Fail(core::ErrorCode::Internal, std::format("could not create entity {}", Id.ToString()));
            }
        }
    }
    std::vector<EntityId> Moved;
    const std::string Transform = TransformComponent::DescribeType().Name;
    for (const EntityId Entity : To.GetAliveEntitiesSorted()) {
        const core::Uuid Id = To.GetUuid(Entity);
        const EntityId Target = Live.FindEntityByUuid(Id);
        if (!Live.IsAlive(Target)) {
            continue;
        }
        const core::Json Old = From.SerializeEntity(From.FindEntityByUuid(Id), core::FieldFilter::Saved);
        const core::Json New = To.SerializeEntity(Entity, core::FieldFilter::Saved);
        const core::Json* const OldComponents = Old.IsObject() ? Old.Find("components") : nullptr;
        const ComponentsPatch Patch = FindPatch(
            Live,
            OldComponents != nullptr ? *OldComponents : core::Json::MakeObject(),
            *New.Find("components")
        );
        if (!Patch.Changed.IsEmpty()) {
            if (core::Result<void> Applied =
                    Live.ApplyEntityComponentsJson(Target, Patch.Changed, core::FieldFilter::Saved);
                !Applied) {
                return core::Fail(std::move(Applied).error());
            }
        }
        if (!Patch.Removed.empty()) {
            if (core::Result<void> Removed = Live.RemoveEntityComponentsByName(Target, Patch.Removed); !Removed) {
                return core::Fail(std::move(Removed).error());
            }
        }
        if (OldComponents != nullptr && Old.StringOr("name") != New.StringOr("name")) {
            Live.AddOrReplace<NameComponent>(Target).Name = New.StringOr("name");
        }
        if (Patch.Changed.Contains(Transform)) {
            Moved.push_back(Target);
        }
    }
    for (const EntityId Gone : From.GetAliveEntitiesSorted()) {
        const core::Uuid Id = From.GetUuid(Gone);
        if (const EntityId Target = Live.FindEntityByUuid(Id); !IsIn(To, Id) && Live.IsAlive(Target)) {
            Live.Despawn(Target);
        }
    }
    Live.SyncTransforms();
    std::erase_if(Moved, [&Live](EntityId Entity) {
        return !Live.IsAlive(Entity);
    });
    return Moved;
}

}  // namespace plana::world
