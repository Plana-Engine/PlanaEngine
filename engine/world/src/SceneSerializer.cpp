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

#include "ChangedFields.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/EntityLinks.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

struct SceneEntry {
    core::Uuid Id;
    std::string Name;
    core::Json Components = core::Json::MakeObject();
};

struct SceneFile {
    std::string SceneName = "untitled";
    std::string RequiredGameModule;
    std::vector<SceneEntry> Entities;
};

[[nodiscard]] core::Result<void> CheckSchemaVersion(const core::Json& RootJson) {
    const core::Json* const Version = RootJson.Find("schema_version");
    if (Version != nullptr && Version->IsInteger() && Version->AsI32() == SceneSerializer::CurrentSchemaVersion) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::InvalidData,
        std::format(
            "scene schema_version must be {} (found {}); convert an older scene with python "
            "scripts/content/migrate_scenes.py",
            SceneSerializer::CurrentSchemaVersion,
            Version != nullptr ? core::ToCompactJsonText(*Version) : std::string("none")
        )
    );
}

void ReadSceneEntry(core::JsonObjectReader& Entry, SceneEntry& Out) {
    if (Entry.Has("tag")) {
        Entry.Fail("tag", "is now the Tag component; run scripts/content/migrate_scenes.py on the scene");
        return;
    }
    std::string UuidText;
    Entry.Read("uuid", UuidText);
    Entry.Read("name", Out.Name);
    if (const core::Json* const Components = Entry.Find("components")) {
        if (!Components->IsObject()) {
            Entry.Fail("components", "must be a JSON object");
            return;
        }
        Out.Components = *Components;
    }
    Out.Id = core::Uuid::Parse(UuidText).value_or(core::Uuid{});
    if (Entry.HasError() || Out.Id.IsValid()) {
        return;
    }
    if (Entry.Has("uuid")) {
        Entry.Fail("uuid", std::format("'{}' is not a valid uuid", UuidText));
    } else {
        Entry.Fail(
            "uuid",
            std::format(
                "is missing: entity '{}' has no uuid, so it needs a name no other entity of the file has",
                Out.Name
            )
        );
    }
}

// Takes the file with its names already resolved (SceneSerializer::ResolveFileNames).
[[nodiscard]] core::Result<SceneFile> ReadSceneFile(const core::Json& RootJson) {
    if (!RootJson.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "scene root must be a JSON object");
    }
    if (core::Result<void> Checked = CheckSchemaVersion(RootJson); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    SceneFile File;
    i32 SchemaVersion = 0;
    core::JsonObjectReader Root(RootJson, "scene");
    Root.Read("schema_version", SchemaVersion);
    Root.Read("scene_name", File.SceneName);
    Root.Read("required_game_module", File.RequiredGameModule);
    Root.ReadRequiredArray("entities", File.Entities, ReadSceneEntry);
    if (core::Result<void> Read = Root.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return File;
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

[[nodiscard]] core::Result<void> CheckEntries(const World& Registry, const std::vector<SceneEntry>& Entries) {
    std::unordered_set<core::Uuid, core::UuidHasher> SeenUuids;
    for (const SceneEntry& Entry : Entries) {
        if (!SeenUuids.insert(Entry.Id).second) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("duplicate entity uuid '{}' in scene", Entry.Id.ToString())
            );
        }
        if (core::Result<void> Checked = CheckInstanceRootEntry(Registry, Entry.Id, Entry.Components); !Checked) {
            return Checked;
        }
        if (core::Result<void> Checked = CheckNoRuntimeOnlyComponents(Registry, Entry.Id, Entry.Components); !Checked) {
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
    core::Json Components = Entry.Components;
    if (Components.Contains("Prefab")) {
        InOutPlacedPrefabs.push_back(PlacedPrefab{.Root = Created, .SceneReferences = TakeSceneReferences(Components)});
    }
    return ApplySavedComponents(Target, Created, Components);
}

// Returns what is missing. An instance whose prefab cannot be placed stays as its bare root: the scene file keeps its
// entry, so it is whole again once the prefab is, and the rest of the scene opens.
std::vector<std::string> ExpandPlacedPrefabs(World& Target, const std::vector<PlacedPrefab>& PlacedPrefabs) {
    std::vector<std::string> Missing;
    for (const PlacedPrefab& Placed : PlacedPrefabs) {
        if (const core::Result<void> Expanded = ExpandPrefabInstance(Target, Placed.Root, Placed.SceneReferences);
            !Expanded) {
            const auto* const Name = std::as_const(Target).TryGet<NameComponent>(Placed.Root);
            Missing.push_back(
                std::format(
                    "entity '{}' ({}) is in the scene without what its prefab holds: {}",
                    Name != nullptr ? Name->Name : std::string{},
                    Target.GetUuid(Placed.Root).ToString(),
                    Expanded.error().Message
                )
            );
        }
    }
    return Missing;
}

[[nodiscard]] core::Result<std::vector<std::string>> SpawnEntries(
    World& Target,
    const std::vector<SceneEntry>& Entries,
    const SceneEditSet& InstanceEdits
) {
    std::vector<PlacedPrefab> PlacedPrefabs;
    for (const SceneEntry& Entry : Entries) {
        if (core::Result<void> Spawned = SpawnEntry(Target, Entry, PlacedPrefabs); !Spawned) {
            return core::Fail(std::move(Spawned).error());
        }
    }
    std::vector<std::string> Missing = ExpandPlacedPrefabs(Target, PlacedPrefabs);
    if (core::Result<void> Edited = ApplyInstanceEdits(Target, InstanceEdits); !Edited) {
        return core::Fail(std::move(Edited).error());
    }
    return Missing;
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

[[nodiscard]] core::Json FindPrefabRootComponents(const World& Source, EntityId InstanceRoot) {
    const auto* const Marker = Source.TryGet<PrefabComponent>(InstanceRoot);
    const std::shared_ptr<const PrefabTemplate> Template =
        Marker != nullptr ? Source.GetPrefabs().Find(Marker->Path) : nullptr;
    return Template != nullptr
        ? MakePrefabInstanceEntities(Source, *Template, Source.GetUuid(InstanceRoot)).front().Components
        : core::Json::MakeObject();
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
        EntitiesArray.PushBack(MakeSceneEntry(SourceWorld, Record.Id));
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

void DropDefaultFieldsOf(const World& SourceWorld, core::Json& Entities) {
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

core::Json SceneSerializer::MakeSceneEntry(const World& SourceWorld, EntityId Entity) {
    core::Json Full = SourceWorld.SerializeEntity(Entity, core::FieldFilter::Saved);
    core::Json Components = SceneComponentsOf(SourceWorld, Entity, Full["components"]);
    ClearRuntimeLinks(SourceWorld, Components);
    Full["components"] = std::move(Components);
    return Full;
}

void SceneSerializer::DropDefaultFields(const World& ComponentSource, core::Json& Document) {
    if (core::Json* const Entities = Document.Find("entities")) {
        DropDefaultFieldsOf(ComponentSource, *Entities);
    }
}

void SceneSerializer::ToFileForm(const World& ComponentSource, core::Json& Document, std::string_view NamePrefix) {
    core::Json* const Entities = Document.Find("entities");
    if (Entities == nullptr || !Entities->IsArray()) {
        return;
    }
    DropDefaultFieldsOf(ComponentSource, *Entities);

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
    const core::Json FromPrefab = FindPrefabRootComponents(SourceWorld, Entity);
    core::Json Kept = core::Json::MakeObject();
    for (const auto& [ComponentName, Value] : SerializedComponents.Members()) {
        if (IsPrefabInstanceRootComponent(ComponentName)) {
            Kept[ComponentName] = Value;
            continue;
        }
        const core::Json* const PrefabValue = FromPrefab.Find(ComponentName);
        for (const auto& [FieldKey, FieldValue] : Value.Members()) {
            const core::Json* const PrefabField = PrefabValue != nullptr ? PrefabValue->Find(FieldKey) : nullptr;
            const bool Unset = FieldValue == core::Uuid{}.ToString() ||
                ((FieldValue.IsArray() || FieldValue.IsObject()) && FieldValue.IsEmpty());
            const bool SameAsPrefab = PrefabField != nullptr ? *PrefabField == FieldValue : Unset;
            if (IsReferenceField(SourceWorld, ComponentName, FieldKey) && !SameAsPrefab) {
                Kept[ComponentName][FieldKey] = FieldValue;
            }
        }
    }
    return Kept;
}

core::Result<void> SceneSerializer::FromJson(
    World& TargetWorld,
    const core::Json& FileJson,
    const SceneEditSet& InstanceEdits
) {
    core::Json RootJson = FileJson;
    if (core::Result<void> Resolved = ResolveFileNames(TargetWorld, RootJson); !Resolved) {
        return Resolved;
    }
    const core::Result<SceneFile> File = ReadSceneFile(RootJson);
    if (!File) {
        return core::Fail(File.error());
    }

    World Staging(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(Staging);
    Staging.SetPrefabs(TargetWorld.GetPrefabs());
    if (core::Result<void> Checked = CheckEntries(Staging, File->Entities); !Checked) {
        return Checked;
    }
    if (const auto Spawned = SpawnEntries(Staging, File->Entities, InstanceEdits); !Spawned) {
        return core::Fail(Spawned.error());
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
    TargetWorld.SetSceneName(File->SceneName);
    TargetWorld.SetRequiredGameModule(File->RequiredGameModule);
    TargetWorld.SetPrefabs(std::move(Staging.GetPrefabs()));
    const core::Result<std::vector<std::string>> Missing = SpawnEntries(TargetWorld, File->Entities, InstanceEdits);
    if (!Missing) {
        return core::Fail(Missing.error());
    }
    for (const std::string& Problem : *Missing) {
        PLANA_LOG_ERROR("Scene '{}': {}", File->SceneName, Problem);
    }
    WarnAboutMissingParents(TargetWorld);
    TargetWorld.SyncTransforms();
    return {};
}

namespace {

using UuidSet = std::unordered_set<core::Uuid, core::UuidHasher>;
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
[[nodiscard]] UuidSet DespawnEntitiesOfChangedPrefabs(
    World& Target,
    const std::vector<SceneEntry>& Entries,
    const EntriesByUuid& PreviousEntries
) {
    UuidSet Despawned;
    for (const SceneEntry& Entry : Entries) {
        const EntityId Entity = Target.FindEntityByUuid(Entry.Id);
        if (!Entity.IsValid()) {
            continue;
        }
        const std::string NewPath = PrefabPathOf(Entry.Components);
        const auto* const Live = std::as_const(Target).TryGet<PrefabComponent>(Entity);
        const std::string LivePath = Live != nullptr ? Live->Path.GetPath() : std::string{};
        const core::Json* const PreviousEntry = FindEntry(PreviousEntries, Entry.Id);
        const bool ChangedInFile = PreviousEntry == nullptr || PrefabPathOf((*PreviousEntry)["components"]) != NewPath;
        if (ChangedInFile && LivePath != NewPath) {
            for (const EntityId Member : Target.CollectWithDescendants(Entity)) {
                Despawned.insert(Target.GetUuid(Member));
            }
            Target.Despawn(Entity);
        }
    }
    return Despawned;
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
        core::Json ChangedFields = FindChangedFields(Registry, Name, *PreviousValue, Value);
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
    for (const core::TypeDescriptor* Description : Target.GetRegisteredComponents()) {
        const std::string& Name = Description->Name;
        const bool AddedWhileLive = PreviousComponents != nullptr && !PreviousComponents->Contains(Name);
        if (Name == "Name" || Description->RuntimeOnly || Components.Contains(Name) || AddedWhileLive) {
            continue;
        }
        if (core::Result<void> Removed = Target.RemoveEntityComponentsByName(Entity, {Name}); !Removed) {
            PLANA_LOG_WARN("Scene reload kept {}: {}", Name, Removed.error().Message);
        }
    }
}

// What the scene file no longer sets on the instance goes back to what the prefab says.
[[nodiscard]] core::Json RestoreDroppedReferences(
    const World& Registry,
    const core::Json& FromPrefab,
    const core::Json& Previous,
    const core::Json& Current,
    core::Json Changed
) {
    for (const auto& [ComponentName, PreviousFields] : Previous.Members()) {
        const core::Json* const PrefabFields = FromPrefab.Find(ComponentName);
        if (PrefabFields == nullptr || IsPrefabInstanceRootComponent(ComponentName)) {
            continue;
        }
        const core::Json* const CurrentFields = Current.Find(ComponentName);
        const core::Json Defaults =
            FindChangedFields(Registry, ComponentName, PreviousFields, core::Json::MakeObject());
        for (const auto& [FieldKey, Default] : Defaults.Members()) {
            if (CurrentFields == nullptr || !CurrentFields->Contains(FieldKey)) {
                const core::Json* const PrefabValue = PrefabFields->Find(FieldKey);
                Changed[ComponentName][FieldKey] = PrefabValue != nullptr ? *PrefabValue : Default;
            }
        }
    }
    return Changed;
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
    core::Json Changed = PreviousComponents != nullptr
        ? FindChangedComponents(Target, *PreviousComponents, Entry.Components)
        : Entry.Components;
    core::Json Expected = Entry.Components;
    if (Entry.Components.Contains("Prefab")) {
        const core::Json FromPrefab = FindPrefabRootComponents(Target, Entity);
        if (PreviousComponents != nullptr) {
            Changed =
                RestoreDroppedReferences(Target, FromPrefab, *PreviousComponents, Entry.Components, std::move(Changed));
        }
        for (const auto& [ComponentName, Fields] : FromPrefab.Members()) {
            if (!IsPrefabInstanceRootComponent(ComponentName)) {
                Expected[ComponentName] = Fields;
            }
        }
    }
    if (core::Result<void> Applied = ApplySavedComponents(Target, Entity, Changed); !Applied) {
        return Applied;
    }
    RemoveComponentsMissingInFile(Target, Entity, Expected, PreviousComponents);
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
    const core::Result<SceneFile> File = ReadSceneFile(RootJson);
    if (!File) {
        return core::Fail(File.error());
    }

    World ValidationWorld(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(ValidationWorld);
    ValidationWorld.SetPrefabs(TargetWorld.GetPrefabs());
    if (core::Result<void> Validated = FromJson(ValidationWorld, RootJson); !Validated) {
        return Validated;
    }

    const EntriesByUuid PreviousEntries = IndexEntriesByUuid(PreviousJson);

    TargetWorld.SetSceneName(File->SceneName);
    TargetWorld.SetRequiredGameModule(File->RequiredGameModule);
    const UuidSet MadeAgain = DespawnEntitiesOfChangedPrefabs(TargetWorld, File->Entities, PreviousEntries);

    std::vector<PlacedPrefab> PlacedPrefabs;
    for (const SceneEntry& Entry : File->Entities) {
        const EntityId Existing = TargetWorld.FindEntityByUuid(Entry.Id);
        const core::Json* const PreviousEntry = FindEntry(PreviousEntries, Entry.Id);
        const bool RemovedInPlayOrEdit =
            !Existing.IsValid() && PreviousEntry != nullptr && !MadeAgain.contains(Entry.Id);
        if (RemovedInPlayOrEdit) {
            continue;
        }
        core::Result<void> Reloaded = Existing.IsValid()
            ? PatchEntityFromEntry(TargetWorld, Existing, Entry, PreviousEntry)
            : SpawnEntry(TargetWorld, Entry, PlacedPrefabs);
        if (!Reloaded) {
            return Reloaded;
        }
    }
    // Loading the validation world above told what is missing.
    ExpandPlacedPrefabs(TargetWorld, PlacedPrefabs);

    UuidSet KeptUuids = CollectInstanceMembers(TargetWorld);
    for (const SceneEntry& Entry : File->Entities) {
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
    const core::Result<core::Json> Root = Vfs.ReadJson(LogicalOrPhysicalPath);
    if (!Root) {
        return core::Fail(Root.error().WithContext("scene"));
    }
    return FromJson(TargetWorld, *Root);
}

}  // namespace plana::world
