// Prefab hot reload: a changed prefab file patches its live instances in place, field by field, so runtime state the
// file does not mention (velocities, timers, each instance's placement) stays.

#include <array>
#include <format>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/JsonRead.h"
#include "plana/core/Log.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

// The root's Transform placement and its parent belong to each instance (where it was spawned), never to the file.
constexpr std::string_view ChildOfComponentName = "ChildOf";
constexpr std::array<std::string_view, 3> RootPlacementKeys = {"position", "rotation", "scale"};

[[nodiscard]] nlohmann::json ComponentsOf(const nlohmann::json& Entry) {
    const nlohmann::json* const Components = core::JsonFind(Entry, "components");
    return Components != nullptr ? *Components : nlohmann::json::object();
}

// The fields of one component the file changed: new or changed keys take the file's value, keys the file dropped go
// back to the component's default.
[[nodiscard]] nlohmann::json ChangedFields(
    const World& Target,
    std::string_view ComponentName,
    const nlohmann::json& OldFields,
    const nlohmann::json& NewFields
) {
    nlohmann::json Changed = nlohmann::json::object();
    for (const auto& [Key, Value] : NewFields.items()) {
        const nlohmann::json* const OldValue = core::JsonFind(OldFields, Key);
        if (OldValue == nullptr || *OldValue != Value) {
            Changed[Key] = Value;
        }
    }
    const IComponentPool* const Pool = Target.FindPoolByName(ComponentName);
    const nlohmann::json Defaults = (Pool != nullptr) ? Pool->SerializeDefaultJson() : nlohmann::json::object();
    for (const auto& [Key, Value] : OldFields.items()) {
        if (core::JsonFind(NewFields, Key) == nullptr) {
            if (const nlohmann::json* const Default = core::JsonFind(Defaults, Key); Default != nullptr) {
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
    const nlohmann::json& OldEntry,
    const nlohmann::json& NewEntry,
    std::string& OutError
) {
    const nlohmann::json OldComponents = ComponentsOf(OldEntry);
    const nlohmann::json NewComponents = ComponentsOf(NewEntry);
    nlohmann::json Patch = nlohmann::json::object();
    for (const auto& [ComponentName, NewFields] : NewComponents.items()) {
        if (IsRoot && ComponentName == ChildOfComponentName) {
            continue;
        }
        const nlohmann::json* const OldFields = core::JsonFind(OldComponents, ComponentName);
        nlohmann::json Changed =
            (OldFields != nullptr) ? ChangedFields(Target, ComponentName, *OldFields, NewFields) : NewFields;
        if (IsRoot && ComponentName == "Transform") {
            for (const std::string_view Key : RootPlacementKeys) {
                Changed.erase(std::string(Key));
            }
        }
        if (!Changed.empty() || OldFields == nullptr) {
            Patch[ComponentName] = std::move(Changed);
        }
    }
    std::vector<std::string> Removed;
    for (const auto& [ComponentName, OldFields] : OldComponents.items()) {
        if (core::JsonFind(NewComponents, ComponentName) == nullptr &&
            !(IsRoot && ComponentName == ChildOfComponentName)) {
            Removed.push_back(ComponentName);
        }
    }
    if (!Patch.empty() && !Target.ApplyEntityComponentsJson(Entity, Patch, OutError, core::FieldFlags::Serializable)) {
        return false;
    }
    if (!Removed.empty() && !Target.RemoveEntityComponentsByName(Entity, Removed, OutError)) {
        return false;
    }
    // The root keeps the name its spawn gave it; other entities follow the file.
    const std::string NewName = core::JsonStringOr(NewEntry, "name", "");
    const std::string NewTag = core::JsonStringOr(NewEntry, "tag", "");
    if (!IsRoot &&
        (NewName != core::JsonStringOr(OldEntry, "name", "") || NewTag != core::JsonStringOr(OldEntry, "tag", ""))) {
        auto& EntityName = Target.GetOrAdd<NameComponent>(Entity);
        EntityName.Name = NewName;
        EntityName.Tag = NewTag;
    }
    return true;
}

// Creates an entity the file added, unless its parent was removed from this instance while it ran.
[[nodiscard]] bool SpawnAddedEntity(World& Target, const nlohmann::json& NewEntry, std::string& OutError) {
    const std::string UuidText = core::JsonStringOr(NewEntry, "uuid", "");
    core::Uuid EntityUuid;
    (void)core::Uuid::TryParse(UuidText, EntityUuid);
    const nlohmann::json Components = ComponentsOf(NewEntry);
    const nlohmann::json* const ChildOf = core::JsonFind(Components, ChildOfComponentName);
    const std::string ParentText = (ChildOf != nullptr) ? core::JsonStringOr(*ChildOf, "parent", "") : "";
    core::Uuid ParentUuid;
    if (core::Uuid::TryParse(ParentText, ParentUuid) && !Target.FindEntityByUuid(ParentUuid).IsValid()) {
        return true;
    }
    const std::string Name = core::JsonStringOr(NewEntry, "name", "");
    const EntityId Spawned = Target.SpawnWithUuid(Name, EntityUuid);
    if (!Spawned.IsValid()) {
        OutError = std::format("uuid {} for new entity '{}' is already used", UuidText, Name);
        return false;
    }
    const std::string Tag = core::JsonStringOr(NewEntry, "tag", "");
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
    const nlohmann::json OldEntries = MakePrefabInstanceEntities(Target, Old, InstanceRoot);
    const nlohmann::json NewEntries = MakePrefabInstanceEntities(Target, New, InstanceRoot);
    std::map<std::string, const nlohmann::json*, std::less<>> OldByUuid;
    for (const nlohmann::json& Entry : OldEntries) {
        OldByUuid.emplace(core::JsonStringOr(Entry, "uuid", ""), &Entry);
    }
    for (const nlohmann::json& Entry : NewEntries) {
        const std::string UuidText = core::JsonStringOr(Entry, "uuid", "");
        const auto Found = OldByUuid.find(UuidText);
        if (Found == OldByUuid.end()) {
            if (!SpawnAddedEntity(Target, Entry, OutError)) {
                return false;
            }
            continue;
        }
        const nlohmann::json& OldEntry = *Found->second;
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

bool PrefabLibrary::Reload(
    World& Target,
    const PrefabPath& Path,
    const nlohmann::json& RootJson,
    std::string& OutError
) {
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
    std::as_const(Target).EachDeterministic<PrefabComponent>([&](EntityId Entity, const PrefabComponent& Marker) {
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
