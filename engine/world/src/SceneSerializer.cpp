#include "plana/world/SceneSerializer.h"

#include <algorithm>
#include <format>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

struct SceneHeader {
    std::string SceneName;
    std::string RequiredGameModule;
};

bool ValidateSceneHeader(const core::Json& RootJson, SceneHeader& OutHeader, std::string& OutError) {
    if (!RootJson.IsObject()) {
        OutError = "scene root must be a JSON object";
        return false;
    }

    // One scene format: older versions are converted on disk by scripts/migrate_scenes.py, never at load time.
    if (!RootJson.Contains("schema_version") || !RootJson["schema_version"].IsInteger() ||
        RootJson["schema_version"].AsI32().value_or(0) != SceneSerializer::CurrentSchemaVersion) {
        OutError = std::format(
            "scene schema_version must be {} (found {}); convert an older scene with python scripts/migrate_scenes.py",
            SceneSerializer::CurrentSchemaVersion,
            RootJson.Contains("schema_version") ? core::ToCompactJsonText(RootJson["schema_version"])
                                                : std::string("none")
        );
        return false;
    }

    if (RootJson.Contains("scene_name") && !RootJson["scene_name"].IsString()) {
        OutError = "'scene_name' must be a string";
        return false;
    }
    OutHeader.SceneName =
        RootJson.Contains("scene_name") ? *RootJson["scene_name"].AsString() : std::string("untitled");

    if (RootJson.Contains("required_game_module") && !RootJson["required_game_module"].IsString()) {
        OutError = "'required_game_module' must be a string";
        return false;
    }
    OutHeader.RequiredGameModule = RootJson.StringOr("required_game_module");

    if (!RootJson.Contains("entities") || !RootJson["entities"].IsArray()) {
        OutError = "scene must contain an 'entities' array";
        return false;
    }

    return true;
}

bool ParseEntityEntry(
    const core::Json& EntryJson,
    core::Uuid& OutUuid,
    std::string& OutName,
    std::string& OutTag,
    const core::Json*& OutComponents,
    std::string& OutError
) {
    if (!EntryJson.IsObject()) {
        OutError = "entity entry must be a JSON object";
        return false;
    }

    OutUuid = core::Uuid{};
    if (EntryJson.Contains("uuid")) {
        if (!EntryJson["uuid"].IsString() || !core::Uuid::TryParse(*EntryJson["uuid"].AsString(), OutUuid) ||
            !OutUuid.IsValid()) {
            OutError = "entity 'uuid' is invalid";
            return false;
        }
    }

    if (EntryJson.Contains("name") && !EntryJson["name"].IsString()) {
        OutError = "entity 'name' must be a string";
        return false;
    }
    if (EntryJson.Contains("tag") && !EntryJson["tag"].IsString()) {
        OutError = "entity 'tag' must be a string";
        return false;
    }
    OutName = EntryJson.Contains("name") ? *EntryJson["name"].AsString() : std::string{};
    OutTag = EntryJson.Contains("tag") ? *EntryJson["tag"].AsString() : std::string{};

    static const core::Json EmptyObject = core::Json::MakeObject();
    if (EntryJson.Contains("components")) {
        if (!EntryJson["components"].IsObject()) {
            OutError = "entity 'components' must be a JSON object";
            return false;
        }
        OutComponents = &EntryJson["components"];
    } else {
        OutComponents = &EmptyObject;
    }
    return true;
}

[[nodiscard]] core::Json MakeSceneEntry(const World& SourceWorld, EntityId Entity, const std::string& UuidText) {
    core::Json Full = SourceWorld.SerializeEntity(Entity);
    return core::Json{
        {"uuid", UuidText},
        {"name", Full.StringOr("name")},
        {"tag", Full.StringOr("tag")},
        {"components", SceneSerializer::SceneComponentsOf(SourceWorld, Entity, Full["components"])},
    };
}

[[nodiscard]] bool IsInstanceRootComponent(std::string_view ComponentName) {
    return std::ranges::find(PrefabInstanceRootComponents, ComponentName) != PrefabInstanceRootComponents.end();
}

// An instance root's entry holds only its placement, parent and prefab; the rest comes from the prefab file.
[[nodiscard]] bool CheckInstanceRootEntry(const core::Uuid& Id, const core::Json& Components, std::string& OutError) {
    if (!Components.Contains("Prefab")) {
        return true;
    }
    for (const auto& [ComponentName, Value] : Components.Members()) {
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

core::Json SceneSerializer::SaveToJson(const World& SourceWorld) {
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

    core::Json EntitiesArray = core::Json::MakeArray();
    for (const SortedEntityRecord& Record : Sorted) {
        EntitiesArray.PushBack(MakeSceneEntry(SourceWorld, Record.Id, Record.UuidText));
    }

    core::Json Root{
        {"schema_version", CurrentSchemaVersion},
        {"scene_name", SourceWorld.GetSceneName()},
    };
    if (!SourceWorld.GetRequiredGameModule().empty()) {
        Root["required_game_module"] = SourceWorld.GetRequiredGameModule();
    }
    Root["entities"] = std::move(EntitiesArray);
    return Root;
}

core::Json SceneSerializer::SceneComponentsOf(
    const World& SourceWorld,
    EntityId Entity,
    const core::Json& SerializedComponents
) {
    if (SourceWorld.TryGet<PrefabComponent>(Entity) == nullptr) {
        return SerializedComponents;
    }
    core::Json Kept = core::Json::MakeObject();
    for (const auto& [ComponentName, Value] : SerializedComponents.Members()) {
        if (IsInstanceRootComponent(ComponentName)) {
            Kept[ComponentName] = Value;
        }
    }
    return Kept;
}

bool SceneSerializer::LoadFromJson(World& TargetWorld, const core::Json& RootJson, std::string& OutError) {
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

    for (const core::Json& Entry : RootJson["entities"].Elements()) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const core::Json* Components = nullptr;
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
    // Every component's required components (TypeBuilder::Requires) are on its entity and none it conflicts with
    // (TypeBuilder::ConflictsWith), prefab instances included.
    if (const std::string RuleErrors = Staging.FindAllComponentRuleErrors(); !RuleErrors.empty()) {
        OutError = std::format("scene entities break component rules:\n{}", RuleErrors);
        return false;
    }

    // Commit validated scene into TargetWorld.
    TargetWorld.Clear();
    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    TargetWorld.GetPrefabs() = std::move(Staging.GetPrefabs());
    for (const core::Json& Entry : RootJson["entities"].Elements()) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const core::Json* Components = nullptr;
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
    const core::Json& RootJson,
    std::string& OutError,
    const core::Json* PreviousJson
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

    std::unordered_map<core::Uuid, const core::Json*, core::UuidHasher> PreviousEntitiesByUuid;
    if (PreviousJson != nullptr && PreviousJson->IsObject() && PreviousJson->Contains("entities") &&
        (*PreviousJson)["entities"].IsArray()) {
        for (const core::Json& PreviousEntity : (*PreviousJson)["entities"].Elements()) {
            if (PreviousEntity.IsObject() && PreviousEntity.Contains("uuid") && PreviousEntity["uuid"].IsString()) {
                core::Uuid PreviousUuid{};
                if (core::Uuid::TryParse(*PreviousEntity["uuid"].AsString(), PreviousUuid) && PreviousUuid.IsValid()) {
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

    for (const core::Json& Entry : RootJson["entities"].Elements()) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const core::Json* Components = nullptr;
        // Validation above already parsed every entry; the check keeps Components non-null here.
        if (!ParseEntityEntry(Entry, Id, Name, Tag, Components, OutError)) {
            return false;
        }

        const core::Json* PreviousEntry = nullptr;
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
        const bool IsInstanceRoot = Components->Contains("Prefab");
        if (NewlySpawned && IsInstanceRoot) {
            NewInstanceRoots.push_back(Entity);
        }

        const std::string PreviousName =
            (PreviousEntry != nullptr && PreviousEntry->Contains("name") && (*PreviousEntry)["name"].IsString())
            ? *(*PreviousEntry)["name"].AsString()
            : std::string{};
        const std::string PreviousTag =
            (PreviousEntry != nullptr && PreviousEntry->Contains("tag") && (*PreviousEntry)["tag"].IsString())
            ? *(*PreviousEntry)["tag"].AsString()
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

        if (NewlySpawned || PreviousEntry == nullptr || !PreviousEntry->Contains("components") ||
            !(*PreviousEntry)["components"].IsObject()) {
            if (!TargetWorld.ApplyEntityComponentsJson(Entity, *Components, OutError, core::FieldFlags::Serializable)) {
                return false;
            }
        } else {
            // Delta-only patch: overwrite component fields that changed on disk AND revert fields
            // explicitly deleted from disk back to component defaults, while preserving untouched
            // live runtime state (such as FreeCamera / KinematicMotion).
            const core::Json& PreviousComponents = (*PreviousEntry)["components"];
            core::Json DeltaComponents = core::Json::MakeObject();
            for (const auto& [ComponentName, ComponentValue] : Components->Members()) {
                if (!PreviousComponents.Contains(ComponentName) || !PreviousComponents[ComponentName].IsObject() ||
                    !ComponentValue.IsObject()) {
                    DeltaComponents[ComponentName] = ComponentValue;
                    continue;
                }
                const core::Json& OldComponentValue = PreviousComponents[ComponentName];
                core::Json ChangedFields = core::Json::MakeObject();
                for (const auto& [FieldKey, FieldValue] : ComponentValue.Members()) {
                    if (!OldComponentValue.Contains(FieldKey) || OldComponentValue[FieldKey] != FieldValue) {
                        ChangedFields[FieldKey] = FieldValue;
                    }
                }
                if (const IComponentPool* Pool = TargetWorld.FindPoolByName(ComponentName); Pool != nullptr) {
                    core::Json DefaultJson;
                    for (const auto& [OldKey, OldValue] : OldComponentValue.Members()) {
                        (void)OldValue;
                        if (!ComponentValue.Contains(OldKey)) {
                            if (DefaultJson.IsNull()) {
                                DefaultJson = Pool->SerializeDefaultJson();
                            }
                            if (DefaultJson.IsObject() && DefaultJson.Contains(OldKey)) {
                                ChangedFields[OldKey] = DefaultJson[OldKey];
                            }
                        }
                    }
                }
                if (!ChangedFields.IsEmpty()) {
                    DeltaComponents[ComponentName] = std::move(ChangedFields);
                }
            }
            if (!DeltaComponents.IsEmpty() &&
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
            if (!Components->Contains(Description->Name)) {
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

    std::optional<core::Json> ParsedText = core::Json::Parse(RawText);
    if (!ParsedText.has_value()) {
        OutError = std::format("invalid JSON syntax in scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }

    const core::Json& Parsed = *ParsedText;
    return LoadFromJson(TargetWorld, Parsed, OutError);
}

}  // namespace plana::world
