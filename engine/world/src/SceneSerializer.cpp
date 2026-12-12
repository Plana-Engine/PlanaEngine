#include "plana/world/SceneSerializer.h"

#include <algorithm>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

struct SceneHeader {
    std::string SceneName;
    std::string RequiredGameModule;
};

core::Result<SceneHeader> ValidateSceneHeader(const core::Json& RootJson) {
    if (!RootJson.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "scene root must be a JSON object");
    }

    // One scene format: older versions are converted on disk by scripts/migrate_scenes.py, never at load time.
    if (!RootJson.Contains("schema_version") || !RootJson["schema_version"].IsInteger() ||
        RootJson["schema_version"].AsI32().value_or(0) != SceneSerializer::CurrentSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "scene schema_version must be {} (found {}); convert an older scene with python "
                "scripts/migrate_scenes.py",
                SceneSerializer::CurrentSchemaVersion,
                RootJson.Contains("schema_version") ? core::ToCompactJsonText(RootJson["schema_version"])
                                                    : std::string("none")
            )
        );
    }

    if (RootJson.Contains("scene_name") && !RootJson["scene_name"].IsString()) {
        return core::Fail(core::ErrorCode::InvalidData, "'scene_name' must be a string");
    }
    SceneHeader Header;
    Header.SceneName = RootJson.Contains("scene_name") ? *RootJson["scene_name"].AsString() : std::string("untitled");

    if (RootJson.Contains("required_game_module") && !RootJson["required_game_module"].IsString()) {
        return core::Fail(core::ErrorCode::InvalidData, "'required_game_module' must be a string");
    }
    Header.RequiredGameModule = RootJson.StringOr("required_game_module");

    if (!RootJson.Contains("entities") || !RootJson["entities"].IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "scene must contain an 'entities' array");
    }

    return Header;
}

// One entry of a scene's 'entities' array; Components points into the entry (or at an empty object).
struct SceneEntry {
    core::Uuid Id;
    std::string Name;
    const core::Json* Components = nullptr;
};

core::Result<SceneEntry> ParseEntityEntry(const core::Json& EntryJson) {
    if (!EntryJson.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "entity entry must be a JSON object");
    }

    SceneEntry Entry;
    if (EntryJson.Contains("uuid")) {
        if (!EntryJson["uuid"].IsString() || !core::Uuid::TryParse(*EntryJson["uuid"].AsString(), Entry.Id) ||
            !Entry.Id.IsValid()) {
            return core::Fail(core::ErrorCode::InvalidData, "entity 'uuid' is invalid");
        }
    }

    if (EntryJson.Contains("name") && !EntryJson["name"].IsString()) {
        return core::Fail(core::ErrorCode::InvalidData, "entity 'name' must be a string");
    }
    if (EntryJson.Contains("tag")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "entity 'tag' is now the Tag component; run scripts/migrate_scenes.py on the scene"
        );
    }
    Entry.Name = EntryJson.Contains("name") ? *EntryJson["name"].AsString() : std::string{};

    static const core::Json EmptyObject = core::Json::MakeObject();
    if (EntryJson.Contains("components")) {
        if (!EntryJson["components"].IsObject()) {
            return core::Fail(core::ErrorCode::InvalidData, "entity 'components' must be a JSON object");
        }
        Entry.Components = &EntryJson["components"];
    } else {
        Entry.Components = &EmptyObject;
    }
    return Entry;
}

[[nodiscard]] core::Json MakeSceneEntry(const World& SourceWorld, EntityId Entity, const std::string& UuidText) {
    core::Json Full = SourceWorld.SerializeEntity(Entity);
    core::Json Components = SceneSerializer::SceneComponentsOf(SourceWorld, Entity, Full["components"]);
    SceneSerializer::ClearRuntimeLinks(SourceWorld, Components);
    return core::Json{
        {"uuid", UuidText},
        {"name", Full.StringOr("name")},
        {"components", std::move(Components)},
    };
}

// Replaces every string in Value that is one of RuntimeUuids with the unset Uuid. Links are reflected as Uuid strings
// (FieldCodec<EntityRef>), and no other field holds a string equal to a live entity's Uuid.
void ClearLinksIn(core::Json& Value, const std::unordered_set<std::string>& RuntimeUuids, const std::string& Unset) {
    if (const std::string* Text = Value.AsString(); Text != nullptr) {
        if (RuntimeUuids.contains(*Text)) {
            Value = Unset;
        }
        return;
    }
    for (core::Json& Element : Value.Elements()) {
        ClearLinksIn(Element, RuntimeUuids, Unset);
    }
    std::vector<std::string> Keys;
    for (const auto& [Key, Member] : std::as_const(Value).Members()) {
        Keys.push_back(Key);
    }
    for (const std::string& Key : Keys) {
        ClearLinksIn(Value[Key], RuntimeUuids, Unset);
    }
}

// A scene entry's components may not hold a runtime-only component (a Player): the engine makes those while the game
// runs.
[[nodiscard]] core::Result<void> CheckNoRuntimeOnlyComponents(
    const World& Registry,
    const core::Uuid& Id,
    const core::Json& Components
) {
    for (const core::TypeDescriptor* Description : Registry.GetRegisteredComponents()) {
        if (Description->RuntimeOnly && Components.Contains(Description->Name)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "entity {} holds the runtime-only component {}, which the engine makes while the game runs and "
                    "a scene never holds; run scripts/migrate_scenes.py on the scene",
                    Id.ToString(),
                    Description->Name
                )
            );
        }
    }
    return {};
}

[[nodiscard]] bool IsInstanceRootComponent(std::string_view ComponentName) {
    return std::ranges::find(PrefabInstanceRootComponents, ComponentName) != PrefabInstanceRootComponents.end();
}

// An instance root's entry holds its placement, parent and prefab, and the reference fields of its other components
// (its links to the rest of the scene); every other value comes from the prefab file.
[[nodiscard]] core::Result<void> CheckInstanceRootEntry(
    const World& Source,
    const core::Uuid& Id,
    const core::Json& Components
) {
    if (!Components.Contains("Prefab")) {
        return {};
    }
    for (const auto& [ComponentName, Value] : Components.Members()) {
        if (IsInstanceRootComponent(ComponentName)) {
            continue;
        }
        if (!Value.IsObject() || Value.IsEmpty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("entity {}: {} must name the reference fields it sets", Id.ToString(), ComponentName)
            );
        }
        for (const auto& [FieldKey, FieldValue] : Value.Members()) {
            if (!IsReferenceField(Source, ComponentName, FieldKey)) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "entity {} is a prefab instance root, so besides Transform, ChildOf and Prefab it holds only "
                        "reference fields (links to other entities), not {}.{} (change the prefab file)",
                        Id.ToString(),
                        ComponentName,
                        FieldKey
                    )
                );
            }
        }
    }
    return {};
}

// Scene references (TakeSceneReferences) of the instance roots a scene holds, by root uuid.
using SceneReferenceMap = std::unordered_map<core::Uuid, core::Json, core::UuidHasher>;

// Brings in the rest of every prefab instance whose root the scene holds.
[[nodiscard]] core::Result<void> ExpandPrefabInstances(World& Target, const SceneReferenceMap& References) {
    std::vector<EntityId> Roots;
    Target.Each<PrefabComponent>([&Roots](EntityId Entity, const PrefabComponent& /*Marker*/) {
        Roots.push_back(Entity);
    });
    const core::Json NoReferences = core::Json::MakeObject();
    for (const EntityId Root : Roots) {
        const auto Found = References.find(Target.GetUuid(Root));
        const core::Json& RootReferences = Found != References.end() ? Found->second : NoReferences;
        if (const core::Result<void> Expanded = ExpandPrefabInstance(Target, Root, RootReferences); !Expanded) {
            return core::Fail(Expanded.error().WithContext(std::format("entity {}", Target.GetUuid(Root).ToString())));
        }
    }
    return {};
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

core::Json SceneSerializer::ToJson(const World& SourceWorld) {
    struct SortedEntityRecord {
        std::string UuidText;
        EntityId Id{};
    };

    const std::vector<EntityId> Alive = SourceWorld.GetAliveEntitiesSorted();
    const std::unordered_set<core::Uuid, core::UuidHasher> InstanceMembers = CollectInstanceMembers(SourceWorld);
    std::vector<SortedEntityRecord> Sorted;
    Sorted.reserve(Alive.size());
    for (const EntityId Entity : Alive) {
        if (InstanceMembers.contains(SourceWorld.GetUuid(Entity)) || SourceWorld.IsSpawnedAtRuntime(Entity)) {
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

void SceneSerializer::ClearRuntimeLinks(const World& SourceWorld, core::Json& Components) {
    std::unordered_set<std::string> RuntimeUuids;
    SourceWorld.Each<RuntimeSpawnedComponent>([&](EntityId Entity, const RuntimeSpawnedComponent& /*Marker*/) {
        RuntimeUuids.insert(SourceWorld.GetUuid(Entity).ToString());
    });
    if (!RuntimeUuids.empty()) {
        ClearLinksIn(Components, RuntimeUuids, core::Uuid{}.ToString());
    }
}

core::Json SceneSerializer::SceneComponentsOf(
    const World& SourceWorld,
    EntityId Entity,
    const core::Json& SerializedComponents
) {
    const auto* const Marker = SourceWorld.TryGet<PrefabComponent>(Entity);
    if (Marker == nullptr) {
        return SerializedComponents;
    }
    // What the prefab gives the root, to keep only the reference fields this scene set to something else.
    const std::shared_ptr<const PrefabTemplate> Template = SourceWorld.GetPrefabs().Find(Marker->Path);
    const core::Json FromPrefab = Template != nullptr
        ? MakePrefabInstanceEntities(SourceWorld, *Template, SourceWorld.GetUuid(Entity))[0]["components"]
        : core::Json::MakeObject();
    core::Json Kept = core::Json::MakeObject();
    for (const auto& [ComponentName, Value] : SerializedComponents.Members()) {
        if (IsInstanceRootComponent(ComponentName)) {
            Kept[ComponentName] = Value;
            continue;
        }
        const core::Json* const PrefabValue = FromPrefab.Find(ComponentName);
        for (const auto& [FieldKey, FieldValue] : Value.Members()) {
            const core::Json* const PrefabField = PrefabValue != nullptr ? PrefabValue->Find(FieldKey) : nullptr;
            const bool SameAsPrefab =
                PrefabField != nullptr ? *PrefabField == FieldValue : FieldValue == core::Uuid{}.ToString();
            if (IsReferenceField(SourceWorld, ComponentName, FieldKey) && !SameAsPrefab) {
                Kept[ComponentName][FieldKey] = FieldValue;
            }
        }
    }
    return Kept;
}

core::Result<void> SceneSerializer::FromJson(World& TargetWorld, const core::Json& RootJson) {
    core::Result<SceneHeader> HeaderRead = ValidateSceneHeader(RootJson);
    if (!HeaderRead) {
        return core::Fail(std::move(HeaderRead).error());
    }
    const SceneHeader Header = std::move(*HeaderRead);

    // Validate into a staging world first (including any custom registered game components) so
    // syntax/type/duplicate-UUID errors leave TargetWorld intact.
    World Staging(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(Staging);
    Staging.SetSceneName(Header.SceneName);
    Staging.SetRequiredGameModule(Header.RequiredGameModule);
    Staging.GetPrefabs() = TargetWorld.GetPrefabs();
    std::unordered_set<core::Uuid, core::UuidHasher> ExplicitUuids;
    SceneReferenceMap References;

    for (const core::Json& EntryJson : RootJson["entities"].Elements()) {
        core::Result<SceneEntry> Parsed = ParseEntityEntry(EntryJson);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error());
        }
        const SceneEntry& Entry = *Parsed;
        if (Entry.Id.IsValid() && !ExplicitUuids.insert(Entry.Id).second) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("duplicate entity uuid '{}' in scene", Entry.Id.ToString())
            );
        }
        if (core::Result<void> Checked = CheckInstanceRootEntry(Staging, Entry.Id, *Entry.Components); !Checked) {
            return Checked;
        }
        if (core::Result<void> Checked = CheckNoRuntimeOnlyComponents(Staging, Entry.Id, *Entry.Components); !Checked) {
            return Checked;
        }

        // Ids are unique (checked above); an entry without one gets the next seeded Uuid, the same on every load.
        const EntityId Created =
            Entry.Id.IsValid() ? Staging.SpawnWithUuid(Entry.Name, Entry.Id) : Staging.Spawn(Entry.Name);
        core::Json Components = *Entry.Components;
        if (Components.Contains("Prefab")) {
            References.emplace(Staging.GetUuid(Created), TakeSceneReferences(Components));
        }
        if (core::Result<void> Applied =
                Staging.ApplyEntityComponentsJson(Created, Components, core::FieldFlags::Serializable);
            !Applied) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
        }
    }
    if (core::Result<void> Expanded = ExpandPrefabInstances(Staging, References); !Expanded) {
        return Expanded;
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
        if (!Staging.FindEntityByUuid(ChildOf.Parent.Id).IsValid()) {
            return;
        }
        if (const core::Result<void> Valid = Staging.ValidateParent(Entity, ChildOf.Parent.Id); !Valid) {
            HierarchyError = std::format("entity {}: {}", Staging.GetUuid(Entity).ToString(), Valid.error().Message);
        }
    });
    if (!HierarchyError.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(HierarchyError));
    }
    // Every component's required components (TypeBuilder::Requires) are on its entity and none it conflicts with
    // (TypeBuilder::ConflictsWith), prefab instances included.
    if (const std::string RuleErrors = Staging.FindAllComponentRuleErrors(); !RuleErrors.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("scene entities break component rules:\n{}", RuleErrors)
        );
    }

    // Commit validated scene into TargetWorld.
    TargetWorld.Clear();
    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    TargetWorld.GetPrefabs() = std::move(Staging.GetPrefabs());
    for (const core::Json& EntryJson : RootJson["entities"].Elements()) {
        // Validation above already parsed every entry; the check keeps Components non-null here.
        core::Result<SceneEntry> Parsed = ParseEntityEntry(EntryJson);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error());
        }
        const SceneEntry& Entry = *Parsed;
        const EntityId Created =
            Entry.Id.IsValid() ? TargetWorld.SpawnWithUuid(Entry.Name, Entry.Id) : TargetWorld.Spawn(Entry.Name);
        core::Json Components = *Entry.Components;
        if (Components.Contains("Prefab")) {
            (void)TakeSceneReferences(Components);
        }
        (void)TargetWorld.ApplyEntityComponentsJson(Created, Components, core::FieldFlags::Serializable);
    }
    // The staging world expanded the same instances (same uuids, same references), so this cannot fail.
    (void)ExpandPrefabInstances(TargetWorld, References);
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
    return {};
}

core::Result<void> SceneSerializer::HotReloadFromJson(
    World& TargetWorld,
    const core::Json& RootJson,
    const core::Json* PreviousJson
) {
    core::Result<SceneHeader> HeaderRead = ValidateSceneHeader(RootJson);
    if (!HeaderRead) {
        return core::Fail(std::move(HeaderRead).error());
    }
    const SceneHeader Header = std::move(*HeaderRead);

    // Pre-validate every entry (including custom registered components) before mutating
    // TargetWorld.
    World ValidationWorld(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(ValidationWorld);
    ValidationWorld.GetPrefabs() = TargetWorld.GetPrefabs();
    if (core::Result<void> Validated = FromJson(ValidationWorld, RootJson); !Validated) {
        return Validated;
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
    SceneReferenceMap NewInstanceReferences;
    const auto Registered = TargetWorld.GetRegisteredComponents();

    for (const core::Json& EntryJson : RootJson["entities"].Elements()) {
        // Validation above already parsed every entry; the check keeps Components non-null here.
        core::Result<SceneEntry> Parsed = ParseEntityEntry(EntryJson);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error());
        }
        core::Uuid Id = Parsed->Id;
        const std::string& Name = Parsed->Name;
        const core::Json* Components = Parsed->Components;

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
        if (NewlySpawned || PreviousEntry == nullptr || PreviousName != Name) {
            if (!Name.empty()) {
                TargetWorld.AddOrReplace<NameComponent>(Entity).Name = Name;
            } else {
                (void)TargetWorld.Remove<NameComponent>(Entity);
            }
        }

        if (NewlySpawned || PreviousEntry == nullptr || !PreviousEntry->Contains("components") ||
            !(*PreviousEntry)["components"].IsObject()) {
            // A new instance root takes its scene references after its prefab's values (ExpandPrefabInstance).
            core::Json Placement = *Components;
            if (NewlySpawned && IsInstanceRoot) {
                NewInstanceReferences.emplace(Id, TakeSceneReferences(Placement));
            }
            if (core::Result<void> Applied =
                    TargetWorld.ApplyEntityComponentsJson(Entity, Placement, core::FieldFlags::Serializable);
                !Applied) {
                return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
            }
        } else {
            // Delta-only patch: overwrite component fields that changed on disk AND revert fields
            // explicitly deleted from disk back to component defaults, while preserving untouched
            // live runtime state (such as FreeCamera).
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
            if (!DeltaComponents.IsEmpty()) {
                if (core::Result<void> Applied =
                        TargetWorld.ApplyEntityComponentsJson(Entity, DeltaComponents, core::FieldFlags::Serializable);
                    !Applied) {
                    return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
                }
            }
        }

        // Remove serialized components that were deleted from this entity's JSON definition.
        for (const core::TypeDescriptor* Description : Registered) {
            if (Description->Name == "Name" || Description->RuntimeOnly ||
                (IsInstanceRoot && !IsInstanceRootComponent(Description->Name))) {
                continue;
            }
            if (!Components->Contains(Description->Name)) {
                (void)TargetWorld.RemoveEntityComponentsByName(Entity, {Description->Name});
            }
        }
    }

    for (const EntityId Root : NewInstanceRoots) {
        const auto Found = NewInstanceReferences.find(TargetWorld.GetUuid(Root));
        const core::Json SceneReferences =
            Found != NewInstanceReferences.end() ? Found->second : core::Json::MakeObject();
        if (const core::Result<void> Expanded = ExpandPrefabInstance(TargetWorld, Root, SceneReferences); !Expanded) {
            return core::Fail(
                Expanded.error().WithContext(std::format("entity {}", TargetWorld.GetUuid(Root).ToString()))
            );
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
    return {};
}

core::Result<void> SceneSerializer::LoadSceneFile(
    World& TargetWorld,
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("scene file not found: '{}'", LogicalOrPhysicalPath));
    }

    std::optional<core::Json> ParsedText = core::Json::Parse(RawText);
    if (!ParsedText.has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("invalid JSON syntax in scene file '{}'", LogicalOrPhysicalPath)
        );
    }
    return FromJson(TargetWorld, *ParsedText);
}

}  // namespace plana::world
