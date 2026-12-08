#include "plana/world/SceneSerializer.h"

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

struct SceneHeader {
    std::string SceneName;
    std::string RequiredGameModule;
};

bool ValidateSceneHeader(const nlohmann::json& RootJson, SceneHeader& OutHeader, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "scene root must be a JSON object";
        return false;
    }

    // One scene format: older versions are converted on disk by scripts/migrate_scenes.py, never at load time.
    if (!RootJson.contains("schema_version") || !RootJson["schema_version"].is_number_integer() ||
        RootJson["schema_version"].get<i32>() != SceneSerializer::CurrentSchemaVersion) {
        OutError = std::format(
            "scene schema_version must be {} (found {}); convert an older scene with python scripts/migrate_scenes.py",
            SceneSerializer::CurrentSchemaVersion,
            RootJson.contains("schema_version") ? RootJson["schema_version"].dump() : std::string("none")
        );
        return false;
    }

    if (RootJson.contains("scene_name") && !RootJson["scene_name"].is_string()) {
        OutError = "'scene_name' must be a string";
        return false;
    }
    OutHeader.SceneName =
        RootJson.contains("scene_name") ? RootJson["scene_name"].get<std::string>() : std::string("untitled");

    if (RootJson.contains("required_game_module") && !RootJson["required_game_module"].is_string()) {
        OutError = "'required_game_module' must be a string";
        return false;
    }
    OutHeader.RequiredGameModule = RootJson.value("required_game_module", std::string{});

    if (!RootJson.contains("entities") || !RootJson["entities"].is_array()) {
        OutError = "scene must contain an 'entities' array";
        return false;
    }

    return true;
}

bool ParseEntityEntry(
    const nlohmann::json& EntryJson,
    core::Uuid& OutUuid,
    std::string& OutName,
    std::string& OutTag,
    const nlohmann::json*& OutComponents,
    std::string& OutError
) {
    if (!EntryJson.is_object()) {
        OutError = "entity entry must be a JSON object";
        return false;
    }

    OutUuid = core::Uuid{};
    if (EntryJson.contains("uuid")) {
        if (!EntryJson["uuid"].is_string() ||
            !core::Uuid::TryParse(EntryJson["uuid"].get_ref<const std::string&>(), OutUuid) || !OutUuid.IsValid()) {
            OutError = "entity 'uuid' is invalid";
            return false;
        }
    }

    if (EntryJson.contains("name") && !EntryJson["name"].is_string()) {
        OutError = "entity 'name' must be a string";
        return false;
    }
    if (EntryJson.contains("tag") && !EntryJson["tag"].is_string()) {
        OutError = "entity 'tag' must be a string";
        return false;
    }
    OutName = EntryJson.contains("name") ? EntryJson["name"].get<std::string>() : std::string{};
    OutTag = EntryJson.contains("tag") ? EntryJson["tag"].get<std::string>() : std::string{};

    static const nlohmann::json EmptyObject = nlohmann::json::object();
    if (EntryJson.contains("components")) {
        if (!EntryJson["components"].is_object()) {
            OutError = "entity 'components' must be a JSON object";
            return false;
        }
        OutComponents = &EntryJson["components"];
    } else {
        OutComponents = &EmptyObject;
    }
    return true;
}

[[nodiscard]] nlohmann::json MakeSceneEntry(const World& SourceWorld, EntityId Entity, const std::string& UuidText) {
    nlohmann::json Full = SourceWorld.SerializeEntity(Entity);
    return nlohmann::json{
        {"uuid", UuidText},
        {"name", Full.value("name", std::string{})},
        {"tag", Full.value("tag", std::string{})},
        {"components", SceneSerializer::SceneComponentsOf(SourceWorld, Entity, Full["components"])},
    };
}

[[nodiscard]] bool IsInstanceRootComponent(std::string_view ComponentName) {
    return std::ranges::find(PrefabInstanceRootComponents, ComponentName) != PrefabInstanceRootComponents.end();
}

// An instance root's entry holds only its placement, parent and prefab; the rest comes from the prefab file.
[[nodiscard]] bool CheckInstanceRootEntry(
    const core::Uuid& Id,
    const nlohmann::json& Components,
    std::string& OutError
) {
    if (!Components.contains("Prefab")) {
        return true;
    }
    for (const auto& [ComponentName, Value] : Components.items()) {
        if (!IsInstanceRootComponent(ComponentName)) {
            OutError = std::format(
                "entity {} is a prefab instance root, so it holds only Transform, ChildOf and Prefab, not {} (instance "
                "overrides are not supported yet; change the prefab file)",
                Id.ToString(),
                ComponentName
            );
            return false;
        }
    }
    return true;
}

// Brings in the rest of every prefab instance whose root the scene holds.
[[nodiscard]] bool ExpandPrefabInstances(World& Target, std::string& OutError) {
    std::vector<EntityId> Roots;
    Target.Each<PrefabComponent>([&Roots](EntityId Entity, const PrefabComponent& /*Marker*/) {
        Roots.push_back(Entity);
    });
    for (const EntityId Root : Roots) {
        std::string InstanceError;
        if (!ExpandPrefabInstance(Target, Root, InstanceError)) {
            OutError = std::format("entity {}: {}", Target.GetUuid(Root).ToString(), InstanceError);
            return false;
        }
    }
    return true;
}

// Uuids of the entities prefab instances bring in (not their roots): the scene file does not list them.
[[nodiscard]] std::unordered_set<core::Uuid, core::UuidHasher> CollectInstanceMembers(const World& Source) {
    std::unordered_set<core::Uuid, core::UuidHasher> Members;
    Source.Each<PrefabComponent>([&](EntityId Root, const PrefabComponent& /*Marker*/) {
        for (const core::Uuid& Member : ListPrefabInstanceMembers(Source, Root)) {
            Members.insert(Member);
        }
    });
    return Members;
}

}  // namespace

nlohmann::json SceneSerializer::SaveToJson(const World& SourceWorld) {
    struct SortedEntityRecord {
        std::string UuidText;
        EntityId Id{};
    };

    const std::vector<EntityId> Alive = SourceWorld.GetAliveEntitiesSorted();
    const std::unordered_set<core::Uuid, core::UuidHasher> InstanceMembers = CollectInstanceMembers(SourceWorld);
    std::vector<SortedEntityRecord> Sorted;
    Sorted.reserve(Alive.size());
    for (const EntityId Entity : Alive) {
        if (InstanceMembers.contains(SourceWorld.GetUuid(Entity))) {
            continue;
        }
        Sorted.push_back(
            SortedEntityRecord{
                .UuidText = SourceWorld.GetUuid(Entity).ToString(),
                .Id = Entity,
            }
        );
    }

    std::ranges::sort(Sorted, [](const SortedEntityRecord& Lhs, const SortedEntityRecord& Rhs) {
        return Lhs.UuidText < Rhs.UuidText;
    });

    nlohmann::json EntitiesArray = nlohmann::json::array();
    for (const SortedEntityRecord& Record : Sorted) {
        EntitiesArray.push_back(MakeSceneEntry(SourceWorld, Record.Id, Record.UuidText));
    }

    nlohmann::json Root{
        {"schema_version", CurrentSchemaVersion},
        {"scene_name", SourceWorld.GetSceneName()},
    };
    if (!SourceWorld.GetRequiredGameModule().empty()) {
        Root["required_game_module"] = SourceWorld.GetRequiredGameModule();
    }
    Root["entities"] = std::move(EntitiesArray);
    return Root;
}

nlohmann::json SceneSerializer::SceneComponentsOf(
    const World& SourceWorld,
    EntityId Entity,
    const nlohmann::json& SerializedComponents
) {
    if (SourceWorld.TryGet<PrefabComponent>(Entity) == nullptr) {
        return SerializedComponents;
    }
    nlohmann::json Kept = nlohmann::json::object();
    for (const auto& [ComponentName, Value] : SerializedComponents.items()) {
        if (IsInstanceRootComponent(ComponentName)) {
            Kept[ComponentName] = Value;
        }
    }
    return Kept;
}

bool SceneSerializer::LoadFromJson(World& TargetWorld, const nlohmann::json& RootJson, std::string& OutError) {
    SceneHeader Header;
    if (!ValidateSceneHeader(RootJson, Header, OutError)) {
        return false;
    }

    // Validate into a staging world first (including any custom registered game components) so
    // syntax/type/duplicate-UUID errors leave TargetWorld intact.
    World Staging(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(Staging);
    Staging.SetSceneName(Header.SceneName);
    Staging.SetRequiredGameModule(Header.RequiredGameModule);
    Staging.GetPrefabs() = TargetWorld.GetPrefabs();
    std::unordered_set<core::Uuid, core::UuidHasher> ExplicitUuids;

    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Components = nullptr;
        if (!ParseEntityEntry(Entry, Id, Name, Tag, Components, OutError)) {
            return false;
        }
        if (Id.IsValid() && !ExplicitUuids.insert(Id).second) {
            OutError = std::format("duplicate entity uuid '{}' in scene", Id.ToString());
            return false;
        }
        if (!CheckInstanceRootEntry(Id, *Components, OutError)) {
            return false;
        }

        // Ids are unique (checked above); an entry without one gets the next seeded Uuid, the same on every load.
        const EntityId Created = Id.IsValid() ? Staging.SpawnWithUuid(Name, Id) : Staging.Spawn(Name);
        if (!Name.empty() || !Tag.empty()) {
            auto& EntityName = Staging.AddOrReplace<NameComponent>(Created);
            EntityName.Name = Name;
            EntityName.Tag = Tag;
        }
        if (!Staging.ApplyEntityComponentsJson(Created, *Components, OutError, core::FieldFlags::Serializable)) {
            return false;
        }
    }
    if (!ExpandPrefabInstances(Staging, OutError)) {
        return false;
    }

    // Parents: a root-only component (physics body, socket, camera rig...) cannot have one, and a chain must end
    // within World::MaxTransformParentDepth without a cycle. A parent nobody has only warns (below).
    std::string HierarchyError;
    Staging.Each<ChildOfComponent>([&](EntityId Entity, const ChildOfComponent& ChildOf) {
        if (!HierarchyError.empty() || !ChildOf.Parent.IsSet()) {
            return;
        }
        if (const std::string RootOnly = Staging.FindRootOnlyComponent(Entity); !RootOnly.empty()) {
            HierarchyError = std::format(
                "entity {} has ChildOf but its {} component only works on an entity without a parent",
                Staging.GetUuid(Entity).ToString(),
                RootOnly
            );
            return;
        }
        std::string ParentError;
        if (Staging.FindEntityByUuid(ChildOf.Parent.Id).IsValid() &&
            !Staging.ValidateParent(Entity, ChildOf.Parent.Id, ParentError)) {
            HierarchyError = std::format("entity {}: {}", Staging.GetUuid(Entity).ToString(), ParentError);
        }
    });
    if (!HierarchyError.empty()) {
        OutError = HierarchyError;
        return false;
    }
    // Every component's required components (TypeBuilder::Requires) are on its entity, prefab instances included.
    if (const std::string Missing = Staging.FindAllMissingRequiredComponents(); !Missing.empty()) {
        OutError = std::format("scene entities lack required components:\n{}", Missing);
        return false;
    }

    // Commit validated scene into TargetWorld.
    TargetWorld.Clear();
    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    TargetWorld.GetPrefabs() = std::move(Staging.GetPrefabs());
    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Components = nullptr;
        // Validation above already parsed every entry; the check keeps Components non-null here.
        if (!ParseEntityEntry(Entry, Id, Name, Tag, Components, OutError)) {
            return false;
        }

        const EntityId Created = Id.IsValid() ? TargetWorld.SpawnWithUuid(Name, Id) : TargetWorld.Spawn(Name);
        if (!Name.empty() || !Tag.empty()) {
            auto& EntityName = TargetWorld.AddOrReplace<NameComponent>(Created);
            EntityName.Name = Name;
            EntityName.Tag = Tag;
        }
        (void)TargetWorld.ApplyEntityComponentsJson(Created, *Components, OutError, core::FieldFlags::Serializable);
    }
    // The staging world expanded the same instances, so this cannot fail.
    (void)ExpandPrefabInstances(TargetWorld, OutError);
    // A ChildOf parent nobody has is ignored by SyncTransforms (the entity is placed as a root), so say so.
    TargetWorld.Each<ChildOfComponent>([&TargetWorld](EntityId Entity, const ChildOfComponent& ChildOf) {
        if (ChildOf.Parent.IsSet() && !TargetWorld.FindEntityByUuid(ChildOf.Parent.Id).IsValid()) {
            PLANA_LOG_WARN(
                World,
                "Entity {} has ChildOf parent {} but no entity has that Uuid; it is not parented",
                TargetWorld.GetUuid(Entity).ToString(),
                ChildOf.Parent.Id.ToString()
            );
        }
    });
    TargetWorld.SyncTransforms();
    return true;
}

bool SceneSerializer::HotReloadFromJson(
    World& TargetWorld,
    const nlohmann::json& RootJson,
    std::string& OutError,
    const nlohmann::json* PreviousJson
) {
    SceneHeader Header;
    if (!ValidateSceneHeader(RootJson, Header, OutError)) {
        return false;
    }

    // Pre-validate every entry (including custom registered components) before mutating
    // TargetWorld.
    World ValidationWorld(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(ValidationWorld);
    ValidationWorld.GetPrefabs() = TargetWorld.GetPrefabs();
    if (!LoadFromJson(ValidationWorld, RootJson, OutError)) {
        return false;
    }

    std::unordered_map<core::Uuid, const nlohmann::json*, core::UuidHasher> PreviousEntitiesByUuid;
    if (PreviousJson != nullptr && PreviousJson->is_object() && PreviousJson->contains("entities") &&
        (*PreviousJson)["entities"].is_array()) {
        for (const nlohmann::json& PreviousEntity : (*PreviousJson)["entities"]) {
            if (PreviousEntity.is_object() && PreviousEntity.contains("uuid") && PreviousEntity["uuid"].is_string()) {
                core::Uuid PreviousUuid{};
                if (core::Uuid::TryParse(PreviousEntity["uuid"].get_ref<const std::string&>(), PreviousUuid) &&
                    PreviousUuid.IsValid()) {
                    PreviousEntitiesByUuid[PreviousUuid] = &PreviousEntity;
                }
            }
        }
    }

    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    std::unordered_set<core::Uuid, core::UuidHasher> SeenUuids;
    std::vector<EntityId> NewInstanceRoots;
    const auto Registered = TargetWorld.GetRegisteredComponents();

    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Components = nullptr;
        // Validation above already parsed every entry; the check keeps Components non-null here.
        if (!ParseEntityEntry(Entry, Id, Name, Tag, Components, OutError)) {
            return false;
        }

        const nlohmann::json* PreviousEntry = nullptr;
        if (Id.IsValid()) {
            const auto FoundPrevious = PreviousEntitiesByUuid.find(Id);
            if (FoundPrevious != PreviousEntitiesByUuid.end()) {
                PreviousEntry = FoundPrevious->second;
            }
        }

        EntityId Entity = Id.IsValid() ? TargetWorld.FindEntityByUuid(Id) : EntityId{};
        const bool NewlySpawned = !Entity.IsValid();
        if (NewlySpawned) {
            Entity = Id.IsValid() ? TargetWorld.SpawnWithUuid(Name, Id) : TargetWorld.Spawn(Name);
            Id = TargetWorld.GetUuid(Entity);
        }
        SeenUuids.insert(Id);
        const bool IsInstanceRoot = Components->contains("Prefab");
        if (NewlySpawned && IsInstanceRoot) {
            NewInstanceRoots.push_back(Entity);
        }

        const std::string PreviousName =
            (PreviousEntry != nullptr && PreviousEntry->contains("name") && (*PreviousEntry)["name"].is_string())
            ? (*PreviousEntry)["name"].get<std::string>()
            : std::string{};
        const std::string PreviousTag =
            (PreviousEntry != nullptr && PreviousEntry->contains("tag") && (*PreviousEntry)["tag"].is_string())
            ? (*PreviousEntry)["tag"].get<std::string>()
            : std::string{};
        const bool NameOrTagChanged =
            NewlySpawned || PreviousEntry == nullptr || PreviousName != Name || PreviousTag != Tag;

        if (NameOrTagChanged) {
            if (!Name.empty() || !Tag.empty()) {
                auto& EntityName = TargetWorld.AddOrReplace<NameComponent>(Entity);
                EntityName.Name = Name;
                EntityName.Tag = Tag;
            } else {
                (void)TargetWorld.Remove<NameComponent>(Entity);
            }
        }

        if (NewlySpawned || PreviousEntry == nullptr || !PreviousEntry->contains("components") ||
            !(*PreviousEntry)["components"].is_object()) {
            if (!TargetWorld.ApplyEntityComponentsJson(Entity, *Components, OutError, core::FieldFlags::Serializable)) {
                return false;
            }
        } else {
            // Delta-only patch: overwrite component fields that changed on disk AND revert fields
            // explicitly deleted from disk back to component defaults, while preserving untouched
            // live runtime state (such as FreeCamera / KinematicMotion).
            const nlohmann::json& PreviousComponents = (*PreviousEntry)["components"];
            nlohmann::json DeltaComponents = nlohmann::json::object();
            for (const auto& [ComponentName, ComponentValue] : Components->items()) {
                if (!PreviousComponents.contains(ComponentName) || !PreviousComponents[ComponentName].is_object() ||
                    !ComponentValue.is_object()) {
                    DeltaComponents[ComponentName] = ComponentValue;
                    continue;
                }
                const nlohmann::json& OldComponentValue = PreviousComponents[ComponentName];
                nlohmann::json ChangedFields = nlohmann::json::object();
                for (const auto& [FieldKey, FieldValue] : ComponentValue.items()) {
                    if (!OldComponentValue.contains(FieldKey) || OldComponentValue[FieldKey] != FieldValue) {
                        ChangedFields[FieldKey] = FieldValue;
                    }
                }
                if (const IComponentPool* Pool = TargetWorld.FindPoolByName(ComponentName); Pool != nullptr) {
                    nlohmann::json DefaultJson;
                    for (const auto& [OldKey, OldValue] : OldComponentValue.items()) {
                        (void)OldValue;
                        if (!ComponentValue.contains(OldKey)) {
                            if (DefaultJson.is_null()) {
                                DefaultJson = Pool->SerializeDefaultJson();
                            }
                            if (DefaultJson.is_object() && DefaultJson.contains(OldKey)) {
                                ChangedFields[OldKey] = DefaultJson[OldKey];
                            }
                        }
                    }
                }
                if (!ChangedFields.empty()) {
                    DeltaComponents[ComponentName] = std::move(ChangedFields);
                }
            }
            if (!DeltaComponents.empty() &&
                !TargetWorld
                     .ApplyEntityComponentsJson(Entity, DeltaComponents, OutError, core::FieldFlags::Serializable)) {
                return false;
            }
        }

        // Remove serialized components that were deleted from this entity's JSON definition.
        for (const core::TypeDescriptor* Description : Registered) {
            if (Description->Name == "Name" || Description->RuntimeOnly ||
                (IsInstanceRoot && !IsInstanceRootComponent(Description->Name))) {
                continue;
            }
            if (!Components->contains(Description->Name)) {
                std::string RemoveError;
                (void)TargetWorld.RemoveEntityComponentsByName(Entity, {Description->Name}, RemoveError);
            }
        }
    }

    for (const EntityId Root : NewInstanceRoots) {
        std::string InstanceError;
        if (!ExpandPrefabInstance(TargetWorld, Root, InstanceError)) {
            OutError = std::format("entity {}: {}", TargetWorld.GetUuid(Root).ToString(), InstanceError);
            return false;
        }
    }

    // Destroy entities that were removed from the scene file (while preserving dynamically
    // spawned runtime/IPC entities that were never part of PreviousJson, and the entities prefab instances bring in).
    const std::unordered_set<core::Uuid, core::UuidHasher> InstanceMembers = CollectInstanceMembers(TargetWorld);
    const std::vector<EntityId> ExistingAlive = TargetWorld.GetAliveEntitiesSorted();
    for (const EntityId Entity : ExistingAlive) {
        const core::Uuid ExistingUuid = TargetWorld.GetUuid(Entity);
        if (SeenUuids.contains(ExistingUuid) || InstanceMembers.contains(ExistingUuid)) {
            continue;
        }
        const bool WasFromSceneFile = (PreviousJson == nullptr) || PreviousEntitiesByUuid.contains(ExistingUuid);
        if (WasFromSceneFile) {
            (void)TargetWorld.Despawn(Entity);
        }
    }

    TargetWorld.SyncTransforms();
    return true;
}

bool SceneSerializer::LoadSceneFile(
    World& TargetWorld,
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("scene file not found: '{}'", LogicalOrPhysicalPath);
        return false;
    }

    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false);
    if (Parsed.is_discarded()) {
        OutError = std::format("invalid JSON syntax in scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return LoadFromJson(TargetWorld, Parsed, OutError);
}

}  // namespace plana::world
