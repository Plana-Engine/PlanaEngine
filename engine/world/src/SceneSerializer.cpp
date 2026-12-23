#include "plana/world/SceneSerializer.h"

#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "EntityLinks.h"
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

    if (!RootJson.Contains("schema_version") || !RootJson["schema_version"].IsInteger() ||
        RootJson["schema_version"].AsI32().value_or(0) != SceneSerializer::CurrentSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "scene schema_version must be {} (found {}); convert an older scene with python "
                "scripts/content/migrate_scenes.py",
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
        const std::string* const UuidText = EntryJson["uuid"].AsString();
        Entry.Id = UuidText != nullptr ? core::Uuid::Parse(*UuidText).value_or(core::Uuid{}) : core::Uuid{};
        if (!Entry.Id.IsValid()) {
            return core::Fail(core::ErrorCode::InvalidData, "entity 'uuid' is invalid");
        }
    }

    if (EntryJson.Contains("name") && !EntryJson["name"].IsString()) {
        return core::Fail(core::ErrorCode::InvalidData, "entity 'name' must be a string");
    }
    if (EntryJson.Contains("tag")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "entity 'tag' is now the Tag component; run scripts/content/migrate_scenes.py on the scene"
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
    if (!Entry.Id.IsValid()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "entity '{}' has no uuid: an entity without \"uuid\" needs a name no other entity of the file has",
                Entry.Name
            )
        );
    }
    return Entry;
}

[[nodiscard]] core::Json MakeSceneEntry(const World& SourceWorld, EntityId Entity, const std::string& UuidText) {
    core::Json Full = SourceWorld.SerializeEntity(Entity, core::FieldFilter::Saved);
    core::Json Components = SceneSerializer::SceneComponentsOf(SourceWorld, Entity, Full["components"]);
    SceneSerializer::ClearRuntimeLinks(SourceWorld, Components);
    return core::Json{
        {"uuid", UuidText},
        {"name", Full.StringOr("name")},
        {"components", std::move(Components)},
    };
}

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
                    "a scene never holds; run scripts/content/migrate_scenes.py on the scene",
                    Id.ToString(),
                    Description->Name
                )
            );
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckInstanceRootEntry(
    const World& Source,
    const core::Uuid& Id,
    const core::Json& Components
) {
    if (!Components.Contains("Prefab")) {
        return {};
    }
    for (const auto& [ComponentName, Value] : Components.Members()) {
        if (IsPrefabInstanceRootComponent(ComponentName)) {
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

[[nodiscard]] core::Result<std::vector<SceneEntry>> ParseEntityEntries(const core::Json& RootJson) {
    std::vector<SceneEntry> Entries;
    for (const core::Json& EntryJson : RootJson["entities"].Elements()) {
        core::Result<SceneEntry> Parsed = ParseEntityEntry(EntryJson);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error());
        }
        Entries.push_back(std::move(Parsed).value());
    }
    return Entries;
}

[[nodiscard]] core::Result<void> CheckEntries(const World& Registry, const std::vector<SceneEntry>& Entries) {
    std::unordered_set<core::Uuid, core::UuidHasher> SeenUuids;
    for (const SceneEntry& Entry : Entries) {
        if (!SeenUuids.insert(Entry.Id).second) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("duplicate entity uuid '{}' in scene", Entry.Id.ToString())
            );
        }
        if (core::Result<void> Checked = CheckInstanceRootEntry(Registry, Entry.Id, *Entry.Components); !Checked) {
            return Checked;
        }
        if (core::Result<void> Checked = CheckNoRuntimeOnlyComponents(Registry, Entry.Id, *Entry.Components);
            !Checked) {
            return Checked;
        }
    }
    return {};
}

struct PlacedPrefab {
    EntityId Root;
    core::Json SceneReferences;
};

[[nodiscard]] core::Result<void> ApplySavedComponents(World& Target, EntityId Entity, const core::Json& Components) {
    if (core::Result<void> Applied = Target.ApplyEntityComponentsJson(Entity, Components, core::FieldFilter::Saved);
        !Applied) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Applied).error().Message);
    }
    return {};
}

[[nodiscard]] core::Result<void> SpawnEntry(
    World& Target,
    const SceneEntry& Entry,
    std::vector<PlacedPrefab>& InOutPlacedPrefabs
) {
    const EntityId Created = Target.SpawnWithUuid(Entry.Name, Entry.Id);
    core::Json Components = *Entry.Components;
    if (Components.Contains("Prefab")) {
        InOutPlacedPrefabs.push_back(PlacedPrefab{.Root = Created, .SceneReferences = TakeSceneReferences(Components)});
    }
    return ApplySavedComponents(Target, Created, Components);
}

[[nodiscard]] core::Result<void> ExpandPlacedPrefabs(World& Target, const std::vector<PlacedPrefab>& PlacedPrefabs) {
    for (const PlacedPrefab& Placed : PlacedPrefabs) {
        if (const core::Result<void> Expanded = ExpandPrefabInstance(Target, Placed.Root, Placed.SceneReferences);
            !Expanded) {
            return core::Fail(
                Expanded.error().WithContext(std::format("entity {}", Target.GetUuid(Placed.Root).ToString()))
            );
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> SpawnEntries(World& Target, const std::vector<SceneEntry>& Entries) {
    std::vector<PlacedPrefab> PlacedPrefabs;
    for (const SceneEntry& Entry : Entries) {
        if (core::Result<void> Spawned = SpawnEntry(Target, Entry, PlacedPrefabs); !Spawned) {
            return Spawned;
        }
    }
    return ExpandPlacedPrefabs(Target, PlacedPrefabs);
}

[[nodiscard]] core::Result<void> CheckHierarchy(const World& Loaded) {
    core::Result<void> Checked;
    Loaded.Each<ChildOfComponent>([&](EntityId Entity, const ChildOfComponent& ChildOf) {
        if (!Checked || !ChildOf.Parent.IsSet()) {
            return;
        }
        const std::string Uuid = Loaded.GetUuid(Entity).ToString();
        if (const std::string RootOnly = Loaded.FindRootOnlyComponent(Entity); !RootOnly.empty()) {
            Checked = core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "entity {} has ChildOf but its {} component only works on an entity without a parent",
                    Uuid,
                    RootOnly
                )
            );
            return;
        }
        if (!Loaded.FindEntityByUuid(ChildOf.Parent.Id).IsValid()) {
            return;
        }
        if (const core::Result<void> Valid = Loaded.ValidateParent(Entity, ChildOf.Parent.Id); !Valid) {
            Checked =
                core::Fail(core::ErrorCode::InvalidData, std::format("entity {}: {}", Uuid, Valid.error().Message));
        }
    });
    return Checked;
}

void WarnAboutMissingParents(const World& Loaded) {
    Loaded.Each<ChildOfComponent>([&Loaded](EntityId Entity, const ChildOfComponent& ChildOf) {
        if (ChildOf.Parent.IsSet() && !Loaded.FindEntityByUuid(ChildOf.Parent.Id).IsValid()) {
            PLANA_LOG_WARN(
                "Entity {} has ChildOf parent {} but no entity has that Uuid; it is not parented",
                Loaded.GetUuid(Entity).ToString(),
                ChildOf.Parent.Id.ToString()
            );
        }
    });
}

[[nodiscard]] std::unordered_set<core::Uuid, core::UuidHasher> CollectInstanceMembers(const World& Source) {
    std::unordered_set<core::Uuid, core::UuidHasher> Members;
    Source.Each<PrefabComponent>([&](EntityId Root, const PrefabComponent&) {
        for (const core::Uuid& Member : ListPrefabInstanceMembers(Source, Root)) {
            Members.insert(Member);
        }
    });
    return Members;
}

[[nodiscard]] std::string PrefabPathOf(const core::Json& Components) {
    const core::Json* const Prefab = Components.Find("Prefab");
    return Prefab != nullptr ? Prefab->StringOr("path") : std::string{};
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
    ToFileForm(SourceWorld, Root);
    return Root;
}

namespace {

void DropDefaultFields(const World& SourceWorld, core::Json& Entities) {
    for (core::Json& Entry : Entities.Elements()) {
        core::Json* const Components = Entry.Find("components");
        if (Components == nullptr || !Components->IsObject()) {
            continue;
        }
        const bool IsInstanceEntry = Components->Contains("Prefab");
        std::vector<std::string> ComponentNames;
        for (const auto& [ComponentName, Fields] : std::as_const(*Components).Members()) {
            if (Fields.IsObject() && (!IsInstanceEntry || ComponentName == "Transform")) {
                ComponentNames.push_back(ComponentName);
            }
        }
        for (const std::string& ComponentName : ComponentNames) {
            const IComponentPool* const Pool = SourceWorld.FindPoolByName(ComponentName);
            if (Pool == nullptr) {
                continue;
            }
            const core::Json Defaults = Pool->SerializeDefaultJson();
            core::Json& Fields = (*Components)[ComponentName];
            std::vector<std::string> DefaultKeys;
            for (const auto& [FieldKey, FieldValue] : std::as_const(Fields).Members()) {
                if (const core::Json* const Default = Defaults.Find(FieldKey);
                    Default != nullptr && *Default == FieldValue) {
                    DefaultKeys.push_back(FieldKey);
                }
            }
            for (const std::string& Key : DefaultKeys) {
                Fields.Erase(Key);
            }
        }
    }
}

[[nodiscard]] std::unordered_map<std::string, usize> CountNames(const core::Json& Entities) {
    std::unordered_map<std::string, usize> Counts;
    for (const core::Json& Entry : Entities.Elements()) {
        if (const std::string Name = Entry.StringOr("name"); !Name.empty()) {
            ++Counts[Name];
        }
    }
    return Counts;
}

[[nodiscard]] core::Uuid ScopedEntityUuid(std::string_view NamePrefix, std::string_view Name) {
    return NamePrefix.empty() ? core::Uuid::FromName(Name)
                              : core::Uuid::FromName(std::format("{}{}", NamePrefix, Name));
}

}  // namespace

void SceneSerializer::ToFileForm(const World& ComponentSource, core::Json& Document, std::string_view NamePrefix) {
    core::Json* const Entities = Document.Find("entities");
    if (Entities == nullptr || !Entities->IsArray()) {
        return;
    }
    DropDefaultFields(ComponentSource, *Entities);

    const std::unordered_map<std::string, usize> NameCounts = CountNames(*Entities);
    std::unordered_map<std::string, std::string> NameOfUuid;
    for (core::Json& Entry : Entities->Elements()) {
        const std::string Name = Entry.StringOr("name");
        const std::string UuidText = Entry.StringOr("uuid");
        if (Name.empty() || NameCounts.at(Name) != 1 || UuidText.empty() || core::Uuid::Parse(Name).has_value()) {
            continue;
        }
        NameOfUuid.emplace(UuidText, Name);
        if (UuidText == ScopedEntityUuid(NamePrefix, Name).ToString()) {
            Entry.Erase("uuid");
        }
    }
    for (core::Json& Entry : Entities->Elements()) {
        core::Json* const Components = Entry.Find("components");
        if (Components == nullptr) {
            continue;
        }
        ForEachEntityLink(ComponentSource, *Components, [&](std::string_view, std::string_view, core::Json& Slot) {
            if (const std::string* Text = Slot.AsString(); Text != nullptr) {
                if (const auto Found = NameOfUuid.find(*Text); Found != NameOfUuid.end()) {
                    Slot = Found->second;
                }
            }
        });
    }
}

core::Result<void> SceneSerializer::ResolveFileNames(
    const World& ComponentSource,
    core::Json& Document,
    std::string_view NamePrefix
) {
    core::Json* const Entities = Document.Find("entities");
    if (Entities == nullptr || !Entities->IsArray()) {
        return {};
    }
    const std::unordered_map<std::string, usize> NameCounts = CountNames(*Entities);
    std::unordered_map<std::string, std::string> UuidOfName;
    for (core::Json& Entry : Entities->Elements()) {
        if (!Entry.IsObject()) {
            continue;
        }
        const std::string Name = Entry.StringOr("name");
        if (Name.empty() || NameCounts.at(Name) != 1) {
            continue;
        }
        if (!Entry.Contains("uuid")) {
            Entry["uuid"] = ScopedEntityUuid(NamePrefix, Name).ToString();
        }
        if (const std::string* UuidText = Entry["uuid"].AsString(); UuidText != nullptr) {
            UuidOfName.emplace(Name, *UuidText);
        }
    }
    std::string Error;
    for (core::Json& Entry : Entities->Elements()) {
        if (!Entry.IsObject()) {
            continue;
        }
        core::Json* const Components = Entry.Find("components");
        if (Components == nullptr) {
            continue;
        }
        const std::string EntryName = Entry.StringOr("name");
        ForEachEntityLink(
            ComponentSource,
            *Components,
            [&](std::string_view ComponentName, std::string_view FieldLabel, core::Json& Slot) {
                const std::string* Text = Slot.AsString();
                if (!Error.empty() || Text == nullptr || Text->empty() || core::Uuid::Parse(*Text).has_value()) {
                    return;
                }
                if (const auto Found = UuidOfName.find(*Text); Found != UuidOfName.end()) {
                    Slot = Found->second;
                    return;
                }
                const auto Count = NameCounts.find(*Text);
                Error = std::format(
                    "entity '{}': {}.{} '{}' {}",
                    EntryName,
                    ComponentName,
                    FieldLabel,
                    *Text,
                    Count != NameCounts.end()
                        ? "names more than one entity of this file; refer to it by uuid"
                        : "is neither a uuid nor the name of an entity of this file (an entity of another file is "
                          "referred to by uuid)"
                );
            }
        );
        if (!Error.empty()) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
        }
    }
    return {};
}

void SceneSerializer::ClearRuntimeLinks(const World& SourceWorld, core::Json& Components) {
    std::unordered_set<std::string> RuntimeUuids;
    SourceWorld.Each<RuntimeSpawnedComponent>([&](EntityId Entity, const RuntimeSpawnedComponent&) {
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
    const std::shared_ptr<const PrefabTemplate> Template = SourceWorld.GetPrefabs().Find(Marker->Path);
    const core::Json FromPrefab = Template != nullptr
        ? MakePrefabInstanceEntities(SourceWorld, *Template, SourceWorld.GetUuid(Entity))[0]["components"]
        : core::Json::MakeObject();
    core::Json Kept = core::Json::MakeObject();
    for (const auto& [ComponentName, Value] : SerializedComponents.Members()) {
        if (IsPrefabInstanceRootComponent(ComponentName)) {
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

core::Result<void> SceneSerializer::FromJson(World& TargetWorld, const core::Json& FileJson) {
    core::Json RootJson = FileJson;
    if (core::Result<void> Resolved = ResolveFileNames(TargetWorld, RootJson); !Resolved) {
        return Resolved;
    }
    core::Result<SceneHeader> HeaderRead = ValidateSceneHeader(RootJson);
    if (!HeaderRead) {
        return core::Fail(std::move(HeaderRead).error());
    }
    const SceneHeader Header = std::move(*HeaderRead);

    const core::Result<std::vector<SceneEntry>> Entries = ParseEntityEntries(RootJson);
    if (!Entries) {
        return core::Fail(Entries.error());
    }

    World Staging(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(Staging);
    Staging.SetSceneName(Header.SceneName);
    Staging.SetRequiredGameModule(Header.RequiredGameModule);
    Staging.GetPrefabs() = TargetWorld.GetPrefabs();
    if (core::Result<void> Checked = CheckEntries(Staging, *Entries); !Checked) {
        return Checked;
    }
    if (core::Result<void> Spawned = SpawnEntries(Staging, *Entries); !Spawned) {
        return Spawned;
    }
    if (core::Result<void> Checked = CheckHierarchy(Staging); !Checked) {
        return Checked;
    }
    if (const std::string RuleErrors = Staging.FindAllComponentRuleErrors(); !RuleErrors.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("scene entities break component rules:\n{}", RuleErrors)
        );
    }

    TargetWorld.Clear();
    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    TargetWorld.GetPrefabs() = std::move(Staging.GetPrefabs());
    if (core::Result<void> Spawned = SpawnEntries(TargetWorld, *Entries); !Spawned) {
        return Spawned;
    }
    WarnAboutMissingParents(TargetWorld);
    TargetWorld.SyncTransforms();
    return {};
}

namespace {

using EntriesByUuid = std::unordered_map<core::Uuid, const core::Json*, core::UuidHasher>;

[[nodiscard]] EntriesByUuid IndexEntriesByUuid(const core::Json& SceneJson) {
    EntriesByUuid Index;
    const core::Json* const Entities = SceneJson.Find("entities");
    if (Entities == nullptr) {
        return Index;
    }
    for (const core::Json& Entry : Entities->Elements()) {
        if (const std::optional<core::Uuid> Id = core::Uuid::Parse(Entry.StringOr("uuid"));
            Id.has_value() && Id->IsValid()) {
            Index[*Id] = &Entry;
        }
    }
    return Index;
}

[[nodiscard]] const core::Json* FindEntry(const EntriesByUuid& Index, const core::Uuid& Id) {
    const auto Found = Index.find(Id);
    return Found != Index.end() ? Found->second : nullptr;
}

// A patch of its components would leave the old prefab's parts behind and bring in none of the new one's, so an entity
// whose file entry changed to another prefab (or to or from none) is made again as a whole.
void DespawnEntitiesOfChangedPrefabs(
    World& Target,
    const std::vector<SceneEntry>& Entries,
    const EntriesByUuid& PreviousEntries
) {
    for (const SceneEntry& Entry : Entries) {
        const EntityId Entity = Target.FindEntityByUuid(Entry.Id);
        if (!Entity.IsValid()) {
            continue;
        }
        const std::string NewPath = PrefabPathOf(*Entry.Components);
        const auto* const Live = std::as_const(Target).TryGet<PrefabComponent>(Entity);
        const std::string LivePath = Live != nullptr ? Live->Path.GetPath() : std::string{};
        const core::Json* const PreviousEntry = FindEntry(PreviousEntries, Entry.Id);
        const bool ChangedInFile = PreviousEntry == nullptr || PrefabPathOf((*PreviousEntry)["components"]) != NewPath;
        if (ChangedInFile && LivePath != NewPath) {
            Target.Despawn(Entity);
        }
    }
}

[[nodiscard]] core::Json FindChangedFields(
    const core::Json& Previous,
    const core::Json& Current,
    const IComponentPool* Pool
) {
    core::Json Changed = core::Json::MakeObject();
    for (const auto& [Key, Value] : Current.Members()) {
        if (const core::Json* const PreviousValue = Previous.Find(Key);
            PreviousValue == nullptr || *PreviousValue != Value) {
            Changed[Key] = Value;
        }
    }
    const core::Json Defaults = Pool != nullptr ? Pool->SerializeDefaultJson() : core::Json::MakeObject();
    for (const auto& [Key, DefaultValue] : Defaults.Members()) {
        if (Previous.Contains(Key) && !Current.Contains(Key)) {
            Changed[Key] = DefaultValue;
        }
    }
    return Changed;
}

[[nodiscard]] core::Json FindChangedComponents(
    const World& Registry,
    const core::Json& Previous,
    const core::Json& Current
) {
    core::Json Changed = core::Json::MakeObject();
    for (const auto& [Name, Value] : Current.Members()) {
        const core::Json* const PreviousValue = Previous.Find(Name);
        if (PreviousValue == nullptr || !PreviousValue->IsObject() || !Value.IsObject()) {
            Changed[Name] = Value;
            continue;
        }
        core::Json ChangedFields = FindChangedFields(*PreviousValue, Value, Registry.FindPoolByName(Name));
        if (!ChangedFields.IsEmpty()) {
            Changed[Name] = std::move(ChangedFields);
        }
    }
    return Changed;
}

void RemoveComponentsMissingInFile(
    World& Target,
    EntityId Entity,
    const core::Json& Components,
    const core::Json* PreviousComponents
) {
    const bool IsInstanceRoot = Components.Contains("Prefab");
    for (const core::TypeDescriptor* Description : Target.GetRegisteredComponents()) {
        if (Description->Name == "Name" || Description->RuntimeOnly ||
            (IsInstanceRoot && !IsPrefabInstanceRootComponent(Description->Name))) {
            continue;
        }
        const bool AddedLive = PreviousComponents != nullptr && !PreviousComponents->Contains(Description->Name);
        if (!Components.Contains(Description->Name) && !AddedLive) {
            if (core::Result<void> Removed = Target.RemoveEntityComponentsByName(Entity, {Description->Name});
                !Removed) {
                PLANA_LOG_WARN("Scene reload kept {}: {}", Description->Name, Removed.error().Message);
            }
        }
    }
}

[[nodiscard]] core::Result<void> PatchEntityFromEntry(
    World& Target,
    EntityId Entity,
    const SceneEntry& Entry,
    const core::Json* PreviousEntry
) {
    if (PreviousEntry == nullptr || PreviousEntry->StringOr("name") != Entry.Name) {
        if (Entry.Name.empty()) {
            Target.Remove<NameComponent>(Entity);
        } else {
            Target.AddOrReplace<NameComponent>(Entity).Name = Entry.Name;
        }
    }
    const core::Json* const PreviousComponents = PreviousEntry != nullptr ? PreviousEntry->Find("components") : nullptr;
    const core::Json Changed = PreviousComponents != nullptr
        ? FindChangedComponents(Target, *PreviousComponents, *Entry.Components)
        : *Entry.Components;
    if (core::Result<void> Applied = ApplySavedComponents(Target, Entity, Changed); !Applied) {
        return Applied;
    }
    RemoveComponentsMissingInFile(Target, Entity, *Entry.Components, PreviousComponents);
    return {};
}

}  // namespace

core::Result<void> SceneSerializer::HotReloadFromJson(
    World& TargetWorld,
    const core::Json& FileJson,
    const core::Json* PreviousFileJson
) {
    core::Json RootJson = FileJson;
    if (core::Result<void> Resolved = ResolveFileNames(TargetWorld, RootJson); !Resolved) {
        return Resolved;
    }
    core::Json PreviousJson = PreviousFileJson != nullptr ? *PreviousFileJson : core::Json{};
    if (core::Result<void> Resolved = ResolveFileNames(TargetWorld, PreviousJson); !Resolved) {
        PLANA_LOG_WARN("The scene text before this reload has a broken link: {}", Resolved.error().Message);
    }
    core::Result<SceneHeader> HeaderRead = ValidateSceneHeader(RootJson);
    if (!HeaderRead) {
        return core::Fail(std::move(HeaderRead).error());
    }
    const SceneHeader Header = std::move(*HeaderRead);

    World ValidationWorld(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(ValidationWorld);
    ValidationWorld.GetPrefabs() = TargetWorld.GetPrefabs();
    if (core::Result<void> Validated = FromJson(ValidationWorld, RootJson); !Validated) {
        return Validated;
    }

    const core::Result<std::vector<SceneEntry>> Entries = ParseEntityEntries(RootJson);
    if (!Entries) {
        return core::Fail(Entries.error());
    }
    const EntriesByUuid PreviousEntries = IndexEntriesByUuid(PreviousJson);

    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    DespawnEntitiesOfChangedPrefabs(TargetWorld, *Entries, PreviousEntries);

    std::vector<PlacedPrefab> PlacedPrefabs;
    for (const SceneEntry& Entry : *Entries) {
        const EntityId Existing = TargetWorld.FindEntityByUuid(Entry.Id);
        core::Result<void> Reloaded = Existing.IsValid()
            ? PatchEntityFromEntry(TargetWorld, Existing, Entry, FindEntry(PreviousEntries, Entry.Id))
            : SpawnEntry(TargetWorld, Entry, PlacedPrefabs);
        if (!Reloaded) {
            return Reloaded;
        }
    }
    if (core::Result<void> Expanded = ExpandPlacedPrefabs(TargetWorld, PlacedPrefabs); !Expanded) {
        return Expanded;
    }

    std::unordered_set<core::Uuid, core::UuidHasher> KeptUuids = CollectInstanceMembers(TargetWorld);
    for (const SceneEntry& Entry : *Entries) {
        KeptUuids.insert(Entry.Id);
    }
    for (const EntityId Entity : TargetWorld.GetAliveEntitiesSorted()) {
        const core::Uuid Id = TargetWorld.GetUuid(Entity);
        const bool WasFromSceneFile = PreviousFileJson == nullptr || PreviousEntries.contains(Id);
        if (WasFromSceneFile && !KeptUuids.contains(Id)) {
            TargetWorld.Despawn(Entity);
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
    const core::Result<std::string> RawText = Vfs.ReadText(LogicalOrPhysicalPath);
    if (!RawText) {
        return core::Fail(RawText.error().WithContext("scene"));
    }

    std::optional<core::Json> ParsedText = core::Json::Parse(*RawText);
    if (!ParsedText.has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("invalid JSON syntax in scene file '{}'", LogicalOrPhysicalPath)
        );
    }
    return FromJson(TargetWorld, *ParsedText);
}

}  // namespace plana::world
