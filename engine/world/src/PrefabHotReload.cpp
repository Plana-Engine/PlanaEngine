#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ChangedFields.h"
#include "plana/core/Json.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

constexpr std::string_view ChildOfComponentName = "ChildOf";

[[nodiscard]] core::Result<void> PatchEntity(
    World& Target,
    EntityId Entity,
    bool IsRoot,
    const PrefabInstanceEntity& Old,
    const PrefabInstanceEntity& New
) {
    core::Json Patch = core::Json::MakeObject();
    for (const auto& [ComponentName, NewFields] : New.Components.Members()) {
        if (IsRoot && ComponentName == ChildOfComponentName) {
            continue;
        }
        const core::Json* const OldFields = Old.Components.Find(ComponentName);
        core::Json Changed =
            (OldFields != nullptr) ? FindChangedFields(Target, ComponentName, *OldFields, NewFields) : NewFields;
        if (IsRoot && ComponentName == "Transform") {
            ErasePlacement(Changed);
        }
        if (!Changed.IsEmpty() || OldFields == nullptr) {
            Patch[ComponentName] = std::move(Changed);
        }
    }
    std::vector<std::string> Removed;
    for (const auto& [ComponentName, OldFields] : Old.Components.Members()) {
        if (!New.Components.Contains(ComponentName) && !(IsRoot && ComponentName == ChildOfComponentName)) {
            Removed.push_back(ComponentName);
        }
    }
    if (!Patch.IsEmpty()) {
        if (core::Result<void> Applied = Target.ApplyEntityComponentsJson(Entity, Patch, core::FieldFilter::Saved);
            !Applied) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
        }
    }
    if (!Removed.empty()) {
        if (core::Result<void> Dropped = Target.RemoveEntityComponentsByName(Entity, Removed); !Dropped) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Dropped).error().Message);
        }
    }
    if (!IsRoot && New.Name != Old.Name) {
        Target.GetOrAdd<NameComponent>(Entity).Name = New.Name;
    }
    return {};
}

[[nodiscard]] core::Result<void> SpawnAddedEntity(World& Target, const PrefabInstanceEntity& Added) {
    const core::Json* const ChildOf = Added.Components.Find(ChildOfComponentName);
    const std::optional<core::Uuid> ParentUuid =
        ChildOf != nullptr ? core::Uuid::Parse(ChildOf->StringOr("parent")) : std::nullopt;
    if (ParentUuid.has_value() && !Target.FindEntityByUuid(*ParentUuid).IsValid()) {
        return {};
    }
    const EntityId Spawned = Target.SpawnWithUuid(Added.Name, Added.Id);
    if (!Spawned.IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("uuid {} for new entity '{}' is already used", Added.Id.ToString(), Added.Name)
        );
    }
    if (core::Result<void> Applied =
            Target.ApplyEntityComponentsJson(Spawned, Added.Components, core::FieldFilter::Saved);
        !Applied) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
    }
    return {};
}

// What the scene itself put under parts that go away hangs under the nearest part that stays, at the same place.
void ReparentSceneChildren(
    World& Target,
    const std::vector<PrefabInstanceEntity>& OldEntities,
    const std::vector<core::Uuid>& Dropped,
    std::vector<EntityId>& OutReparented
) {
    std::vector<EntityId> Children;
    std::as_const(Target).Each<ChildOfComponent>([&](EntityId Entity, const ChildOfComponent& ChildOf) {
        if (std::ranges::contains(Dropped, ChildOf.Parent.Id) &&
            !std::ranges::contains(OldEntities, Target.GetUuid(Entity), &PrefabInstanceEntity::Id)) {
            Children.push_back(Entity);
        }
    });
    for (const EntityId Child : Children) {
        EntityRef Parent = std::as_const(Target).Get<ChildOfComponent>(Child).Parent;
        TransformComponent Placed = Target.GetOrAdd<TransformComponent>(Child);
        while (std::ranges::contains(Dropped, Parent.Id)) {
            const EntityId Part = Target.FindEntityByUuid(Parent.Id);
            if (const auto* const Under = std::as_const(Target).TryGet<TransformComponent>(Part)) {
                Placed.Position =
                    Under->TransformPoint(core::Vec3{Placed.Position.OffsetFrom(core::WorldPosition64{})});
                Placed.Rotation = glm::normalize(Under->Rotation * Placed.Rotation);
                Placed.Scale = Under->Scale * Placed.Scale;
            }
            const auto* const PartOf = std::as_const(Target).TryGet<ChildOfComponent>(Part);
            Parent = PartOf != nullptr ? PartOf->Parent : EntityRef{};
        }
        Target.AddOrReplace<ChildOfComponent>(Child, ChildOfComponent{.Parent = Parent});
        Target.AddOrReplace<TransformComponent>(Child, Placed);
        OutReparented.push_back(Child);
    }
}

[[nodiscard]] core::Result<void> ReloadInstance(
    World& Target,
    const PrefabTemplate& Old,
    const PrefabTemplate& New,
    const core::Uuid& InstanceRoot,
    std::vector<EntityId>& OutReparented
) {
    const std::vector<PrefabInstanceEntity> OldEntities = MakePrefabInstanceEntities(Target, Old, InstanceRoot);
    const std::vector<PrefabInstanceEntity> NewEntities = MakePrefabInstanceEntities(Target, New, InstanceRoot);
    for (const PrefabInstanceEntity& NewEntity : NewEntities) {
        const auto OldEntity = std::ranges::find(OldEntities, NewEntity.Id, &PrefabInstanceEntity::Id);
        const EntityId Live = Target.FindEntityByUuid(NewEntity.Id);
        core::Result<void> Reloaded;
        if (OldEntity == OldEntities.end()) {
            // A part put back in this instance and then saved to the prefab is here already.
            Reloaded = Live.IsValid() ? core::Result<void>{} : SpawnAddedEntity(Target, NewEntity);
        } else if (Live.IsValid()) {
            Reloaded = PatchEntity(Target, Live, NewEntity.Id == InstanceRoot, *OldEntity, NewEntity);
        }
        if (!Reloaded) {
            return Reloaded;
        }
    }
    std::vector<core::Uuid> Dropped;
    for (const PrefabInstanceEntity& OldEntity : OldEntities) {
        if (!std::ranges::contains(NewEntities, OldEntity.Id, &PrefabInstanceEntity::Id) &&
            Target.FindEntityByUuid(OldEntity.Id).IsValid()) {
            Dropped.push_back(OldEntity.Id);
        }
    }
    ReparentSceneChildren(Target, OldEntities, Dropped, OutReparented);
    for (const core::Uuid& Id : Dropped) {
        if (const EntityId Live = Target.FindEntityByUuid(Id); Live.IsValid()) {
            Target.Despawn(Live);
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> ReloadInstancesOf(
    World& Target,
    const PrefabTemplate& Old,
    const PrefabTemplate& New,
    std::vector<EntityId>& OutReparented
) {
    std::vector<core::Uuid> InstanceRoots;
    std::as_const(Target).Each<PrefabComponent>([&](EntityId Entity, const PrefabComponent& Marker) {
        if (Marker.Path == New.Path) {
            InstanceRoots.push_back(Target.GetUuid(Entity));
        }
    });
    for (const core::Uuid& InstanceRoot : InstanceRoots) {
        if (const core::Result<void> Reloaded = ReloadInstance(Target, Old, New, InstanceRoot, OutReparented);
            !Reloaded) {
            return core::Fail(Reloaded.error().WithContext(
                std::format("prefab '{}': instance {}", New.Path.GetPath(), InstanceRoot.ToString())
            ));
        }
    }
    return {};
}

}  // namespace

core::Result<void> PrefabLibrary::Reload(
    World& Target,
    const core::PrefabPath& Path,
    const core::Json& RootJson,
    std::vector<EntityId>* OutReparented
) {
    if (Files == nullptr) {
        return core::Fail(core::ErrorCode::Unsupported, "this world has no file system to read prefabs from");
    }
    std::vector<std::shared_ptr<const PrefabTemplate>> Updated;
    const auto Add = [&Updated](core::Result<PrefabTemplate> Read) -> core::Result<void> {
        if (!Read) {
            return core::Fail(std::move(Read).error());
        }
        Updated.push_back(std::make_shared<const PrefabTemplate>(*std::move(Read)));
        return {};
    };
    if (core::Result<void> Read = Add(ReadPrefabJson(Target, *Files, Path, RootJson)); !Read) {
        return Read;
    }
    for (const auto& [CachedPath, Template] : Templates) {
        if (!std::ranges::contains(Template->Bases, Path)) {
            continue;
        }
        if (core::Result<void> Read = Add(ReadPrefabFile(Target, *Files, Template->Path)); !Read) {
            return core::Fail(std::move(Read).error().WithContext("variant"));
        }
    }
    for (const std::shared_ptr<const PrefabTemplate>& New : Updated) {
        const std::shared_ptr<const PrefabTemplate> Old = Find(New->Path);
        if (Old != nullptr && Old->Entities.front().LocalUuid != New->Entities.front().LocalUuid) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "prefab '{}': the root uuid changed, so live instances cannot be matched; keep the root uuid",
                    New->Path.GetPath()
                )
            );
        }
        if (core::Result<void> Fits = CheckInstancesCanHold(Target, New->Path, New->Entities.front().Components);
            !Fits) {
            return Fits;
        }
    }
    std::vector<EntityId> Reparented;
    for (const std::shared_ptr<const PrefabTemplate>& New : Updated) {
        const std::shared_ptr<const PrefabTemplate> Old = std::exchange(Templates[New->Path.GetPath()], New);
        if (Old == nullptr) {
            continue;
        }
        if (core::Result<void> Reloaded = ReloadInstancesOf(Target, *Old, *New, Reparented); !Reloaded) {
            return Reloaded;
        }
    }
    if (OutReparented != nullptr) {
        *OutReparented = std::move(Reparented);
    }
    return {};
}

}  // namespace plana::world
