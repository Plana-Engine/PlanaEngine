#include <array>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

constexpr std::string_view ChildOfComponentName = "ChildOf";
constexpr std::array<std::string_view, 3> RootPlacementKeys = {"position", "rotation", "scale"};

[[nodiscard]] core::Json ComponentsOf(const core::Json& Entry) {
    const core::Json* const Components = Entry.Find("components");
    return Components != nullptr ? *Components : core::Json::MakeObject();
}

[[nodiscard]] core::Json ChangedFields(
    const World& Target,
    std::string_view ComponentName,
    const core::Json& OldFields,
    const core::Json& NewFields
) {
    core::Json Changed = core::Json::MakeObject();
    for (const auto& [Key, Value] : NewFields.Members()) {
        const core::Json* const OldValue = OldFields.Find(Key);
        if (OldValue == nullptr || *OldValue != Value) {
            Changed[Key] = Value;
        }
    }
    const IComponentPool* const Pool = Target.FindPoolByName(ComponentName);
    const core::Json Defaults = (Pool != nullptr) ? Pool->SerializeDefaultJson() : core::Json::MakeObject();
    for (const auto& [Key, Value] : OldFields.Members()) {
        if (NewFields.Find(Key) == nullptr) {
            if (const core::Json* const Default = Defaults.Find(Key); Default != nullptr) {
                Changed[Key] = *Default;
            }
        }
    }
    return Changed;
}

[[nodiscard]] core::Result<void> PatchEntity(
    World& Target,
    EntityId Entity,
    bool IsRoot,
    const core::Json& OldEntry,
    const core::Json& NewEntry
) {
    const core::Json OldComponents = ComponentsOf(OldEntry);
    const core::Json NewComponents = ComponentsOf(NewEntry);
    core::Json Patch = core::Json::MakeObject();
    for (const auto& [ComponentName, NewFields] : NewComponents.Members()) {
        if (IsRoot && ComponentName == ChildOfComponentName) {
            continue;
        }
        const core::Json* const OldFields = OldComponents.Find(ComponentName);
        core::Json Changed =
            (OldFields != nullptr) ? ChangedFields(Target, ComponentName, *OldFields, NewFields) : NewFields;
        if (IsRoot && ComponentName == "Transform") {
            for (const std::string_view Key : RootPlacementKeys) {
                Changed.Erase(std::string(Key));
            }
        }
        if (!Changed.IsEmpty() || OldFields == nullptr) {
            Patch[ComponentName] = std::move(Changed);
        }
    }
    std::vector<std::string> Removed;
    for (const auto& [ComponentName, OldFields] : OldComponents.Members()) {
        if (NewComponents.Find(ComponentName) == nullptr && !(IsRoot && ComponentName == ChildOfComponentName)) {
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
    const std::string NewName = NewEntry.StringOr("name", "");
    if (!IsRoot && NewName != OldEntry.StringOr("name", "")) {
        Target.GetOrAdd<NameComponent>(Entity).Name = NewName;
    }
    return {};
}

[[nodiscard]] core::Result<void> SpawnAddedEntity(World& Target, const core::Json& NewEntry) {
    const std::string UuidText = NewEntry.StringOr("uuid", "");
    const std::optional<core::Uuid> EntityUuid = core::Uuid::Parse(UuidText);
    if (!EntityUuid.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not a uuid", UuidText));
    }
    const core::Json Components = ComponentsOf(NewEntry);
    const core::Json* const ChildOf = Components.Find(ChildOfComponentName);
    const std::string ParentText = (ChildOf != nullptr) ? ChildOf->StringOr("parent", "") : "";
    if (const std::optional<core::Uuid> ParentUuid = core::Uuid::Parse(ParentText);
        ParentUuid.has_value() && !Target.FindEntityByUuid(*ParentUuid).IsValid()) {
        return {};
    }
    const std::string Name = NewEntry.StringOr("name", "");
    const EntityId Spawned = Target.SpawnWithUuid(Name, *EntityUuid);
    if (!Spawned.IsValid()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("uuid {} for new entity '{}' is already used", UuidText, Name)
        );
    }
    if (core::Result<void> Applied = Target.ApplyEntityComponentsJson(Spawned, Components, core::FieldFilter::Saved);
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
    const core::Json OldEntries = MakePrefabInstanceEntities(Target, Old, InstanceRoot);
    const core::Json NewEntries = MakePrefabInstanceEntities(Target, New, InstanceRoot);
    std::map<std::string, const core::Json*, std::less<>> OldByUuid;
    for (const core::Json& Entry : OldEntries.Elements()) {
        OldByUuid.emplace(Entry.StringOr("uuid", ""), &Entry);
    }
    for (const core::Json& Entry : NewEntries.Elements()) {
        const std::string UuidText = Entry.StringOr("uuid", "");
        const auto Found = OldByUuid.find(UuidText);
        if (Found == OldByUuid.end()) {
            if (core::Result<void> Spawned = SpawnAddedEntity(Target, Entry); !Spawned) {
                return Spawned;
            }
            continue;
        }
        const core::Json& OldEntry = *Found->second;
        OldByUuid.erase(Found);
        const std::optional<core::Uuid> EntityUuid = core::Uuid::Parse(UuidText);
        const EntityId Entity = EntityUuid.has_value() ? Target.FindEntityByUuid(*EntityUuid) : EntityId{};
        if (!Entity.IsValid()) {
            continue;
        }
        if (core::Result<void> Patched = PatchEntity(Target, Entity, EntityUuid == InstanceRoot, OldEntry, Entry);
            !Patched) {
            return Patched;
        }
    }
    for (const auto& [UuidText, Entry] : OldByUuid) {
        const std::optional<core::Uuid> EntityUuid = core::Uuid::Parse(UuidText);
        const EntityId Entity = EntityUuid.has_value() ? Target.FindEntityByUuid(*EntityUuid) : EntityId{};
        if (Entity.IsValid()) {
            Target.Despawn(Entity);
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
