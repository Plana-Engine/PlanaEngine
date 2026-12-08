// Prefab hot reload: a changed prefab file patches its live instances in place, field by field, so runtime state the
// file does not mention (velocities, timers, each instance's placement) stays.

#include <array>
#include <format>
#include <map>
#include <memory>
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

// The root's Transform placement and its parent belong to each instance (where it was spawned), never to the file.
constexpr std::string_view ChildOfComponentName = "ChildOf";
constexpr std::array<std::string_view, 3> RootPlacementKeys = {"position", "rotation", "scale"};

[[nodiscard]] core::Json ComponentsOf(const core::Json& Entry) {
    const core::Json* const Components = Entry.Find("components");
    return Components != nullptr ? *Components : core::Json::MakeObject();
}

// The fields of one component the file changed: new or changed keys take the file's value, keys the file dropped go
// back to the component's default.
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

// Patches one entity that both versions of the prefab have.
[[nodiscard]] bool PatchEntity(
    World& Target,
    EntityId Entity,
    bool IsRoot,
    const core::Json& OldEntry,
    const core::Json& NewEntry,
    std::string& OutError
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
                (void)Changed.Erase(std::string(Key));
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
    if (!Patch.IsEmpty() &&
        !Target.ApplyEntityComponentsJson(Entity, Patch, OutError, core::FieldFlags::Serializable)) {
        return false;
    }
    if (!Removed.empty() && !Target.RemoveEntityComponentsByName(Entity, Removed, OutError)) {
        return false;
    }
    // The root keeps the name its spawn gave it; other entities follow the file.
    const std::string NewName = NewEntry.StringOr("name", "");
    const std::string NewTag = NewEntry.StringOr("tag", "");
    if (!IsRoot && (NewName != OldEntry.StringOr("name", "") || NewTag != OldEntry.StringOr("tag", ""))) {
        auto& EntityName = Target.GetOrAdd<NameComponent>(Entity);
        EntityName.Name = NewName;
        EntityName.Tag = NewTag;
    }
    return true;
}

// Creates an entity the file added, unless its parent was removed from this instance while it ran.
[[nodiscard]] bool SpawnAddedEntity(World& Target, const core::Json& NewEntry, std::string& OutError) {
    const std::string UuidText = NewEntry.StringOr("uuid", "");
    core::Uuid EntityUuid;
    (void)core::Uuid::TryParse(UuidText, EntityUuid);
    const core::Json Components = ComponentsOf(NewEntry);
    const core::Json* const ChildOf = Components.Find(ChildOfComponentName);
    const std::string ParentText = (ChildOf != nullptr) ? ChildOf->StringOr("parent", "") : "";
    core::Uuid ParentUuid;
    if (core::Uuid::TryParse(ParentText, ParentUuid) && !Target.FindEntityByUuid(ParentUuid).IsValid()) {
        return true;
    }
    const std::string Name = NewEntry.StringOr("name", "");
    const EntityId Spawned = Target.SpawnWithUuid(Name, EntityUuid);
    if (!Spawned.IsValid()) {
        OutError = std::format("uuid {} for new entity '{}' is already used", UuidText, Name);
        return false;
    }
    const std::string Tag = NewEntry.StringOr("tag", "");
    if (!Name.empty() || !Tag.empty()) {
        auto& EntityName = Target.AddOrReplace<NameComponent>(Spawned);
        EntityName.Name = Name;
        EntityName.Tag = Tag;
    }
    return Target.ApplyEntityComponentsJson(Spawned, Components, OutError, core::FieldFlags::Serializable);
}

// Brings one instance from the old to the new version of its prefab. Entities gameplay removed stay removed.
[[nodiscard]] bool ReloadInstance(
    World& Target,
    const PrefabTemplate& Old,
    const PrefabTemplate& New,
    const core::Uuid& InstanceRoot,
    std::string& OutError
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
            if (!SpawnAddedEntity(Target, Entry, OutError)) {
                return false;
            }
            continue;
        }
        const core::Json& OldEntry = *Found->second;
        OldByUuid.erase(Found);
        core::Uuid EntityUuid;
        (void)core::Uuid::TryParse(UuidText, EntityUuid);
        const EntityId Entity = Target.FindEntityByUuid(EntityUuid);
        if (Entity.IsValid() && !PatchEntity(Target, Entity, EntityUuid == InstanceRoot, OldEntry, Entry, OutError)) {
            return false;
        }
    }
    for (const auto& [UuidText, Entry] : OldByUuid) {
        core::Uuid EntityUuid;
        (void)core::Uuid::TryParse(UuidText, EntityUuid);
        if (const EntityId Entity = Target.FindEntityByUuid(EntityUuid); Entity.IsValid()) {
            (void)Target.Despawn(Entity);
        }
    }
    return true;
}

}  // namespace

bool PrefabLibrary::Reload(World& Target, const PrefabPath& Path, const core::Json& RootJson, std::string& OutError) {
    auto Updated = std::make_shared<PrefabTemplate>();
    if (!ReadPrefabJson(Target, Path, RootJson, *Updated, OutError)) {
        return false;
    }
    const auto Cached = Templates.find(Path.GetPath());
    if (Cached == Templates.end()) {
        Templates.emplace(Path.GetPath(), std::move(Updated));
        return true;
    }
    const std::shared_ptr<const PrefabTemplate> Old = Cached->second;
    if (Old->Entities.front().LocalUuid != Updated->Entities.front().LocalUuid) {
        OutError = std::format(
            "prefab '{}': the root uuid changed, so live instances cannot be matched; keep the root uuid",
            Path.GetPath()
        );
        return false;
    }
    Cached->second = Updated;

    std::vector<core::Uuid> InstanceRoots;
    std::as_const(Target).Each<PrefabComponent>([&](EntityId Entity, const PrefabComponent& Marker) {
        if (Marker.Path == Path) {
            InstanceRoots.push_back(Target.GetUuid(Entity));
        }
    });
    for (const core::Uuid& InstanceRoot : InstanceRoots) {
        std::string InstanceError;
        if (!ReloadInstance(Target, *Old, *Updated, InstanceRoot, InstanceError)) {
            OutError =
                std::format("prefab '{}': instance {}: {}", Path.GetPath(), InstanceRoot.ToString(), InstanceError);
            return false;
        }
    }
    return true;
}

}  // namespace plana::world
