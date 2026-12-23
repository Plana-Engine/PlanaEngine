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

[[nodiscard]] core::Result<void> ReloadInstance(
    World& Target,
    const PrefabTemplate& Old,
    const PrefabTemplate& New,
    const core::Uuid& InstanceRoot
) {
    const std::vector<PrefabInstanceEntity> OldEntities = MakePrefabInstanceEntities(Target, Old, InstanceRoot);
    const std::vector<PrefabInstanceEntity> NewEntities = MakePrefabInstanceEntities(Target, New, InstanceRoot);
    for (const PrefabInstanceEntity& NewEntity : NewEntities) {
        const auto OldEntity = std::ranges::find(OldEntities, NewEntity.Id, &PrefabInstanceEntity::Id);
        const EntityId Live = Target.FindEntityByUuid(NewEntity.Id);
        core::Result<void> Reloaded;
        if (OldEntity == OldEntities.end()) {
            Reloaded = SpawnAddedEntity(Target, NewEntity);
        } else if (Live.IsValid()) {
            Reloaded = PatchEntity(Target, Live, NewEntity.Id == InstanceRoot, *OldEntity, NewEntity);
        }
        if (!Reloaded) {
            return Reloaded;
        }
    }
    for (const PrefabInstanceEntity& OldEntity : OldEntities) {
        const bool Dropped = !std::ranges::contains(NewEntities, OldEntity.Id, &PrefabInstanceEntity::Id);
        const EntityId Live = Target.FindEntityByUuid(OldEntity.Id);
        if (Dropped && Live.IsValid()) {
            Target.Despawn(Live);
        }
    }
    return {};
}

}  // namespace

core::Result<void> PrefabLibrary::Reload(World& Target, const core::PrefabPath& Path, const core::Json& RootJson) {
    core::Result<PrefabTemplate> Read = ReadPrefabJson(Target, Path, RootJson);
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    auto Updated = std::make_shared<const PrefabTemplate>(*std::move(Read));
    const auto Cached = Templates.find(Path.GetPath());
    if (Cached == Templates.end()) {
        Templates.emplace(Path.GetPath(), std::move(Updated));
        return {};
    }
    const std::shared_ptr<const PrefabTemplate> Old = Cached->second;
    if (Old->Entities.front().LocalUuid != Updated->Entities.front().LocalUuid) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "prefab '{}': the root uuid changed, so live instances cannot be matched; keep the root uuid",
                Path.GetPath()
            )
        );
    }
    Cached->second = Updated;

    std::vector<core::Uuid> InstanceRoots;
    std::as_const(Target).Each<PrefabComponent>([&](EntityId Entity, const PrefabComponent& Marker) {
        if (Marker.Path == Path) {
            InstanceRoots.push_back(Target.GetUuid(Entity));
        }
    });
    for (const core::Uuid& InstanceRoot : InstanceRoots) {
        if (const core::Result<void> Reloaded = ReloadInstance(Target, *Old, *Updated, InstanceRoot); !Reloaded) {
            return core::Fail(Reloaded.error().WithContext(
                std::format("prefab '{}': instance {}", Path.GetPath(), InstanceRoot.ToString())
            ));
        }
    }
    return {};
}

}  // namespace plana::world
