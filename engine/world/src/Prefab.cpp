#include "plana/world/Prefab.h"

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

constexpr std::string_view PrefabComponentName = "Prefab";
constexpr std::string_view ChildOfComponentName = "ChildOf";
constexpr std::string_view ChildOfParentKey = "parent";

using UuidSet = std::unordered_set<core::Uuid, core::UuidHasher>;

// "'Barrel' (0f3c...)" for messages; unnamed entities show the uuid alone.
[[nodiscard]] std::string DescribeEntity(const PrefabEntity& Entity) {
    if (Entity.Name.empty()) {
        return std::format("entity {}", Entity.LocalUuid.ToString());
    }
    return std::format("entity '{}' ({})", Entity.Name, Entity.LocalUuid.ToString());
}

// Calls Visit(ComponentName, FieldLabel, Linked, Slot) for every set entity link in Components: a Uuid field
// (FieldLabel "target") or each element of a list of them ("targets[2]"). Slot is the JSON string holding the link,
// writable when Components is.
template <typename JsonType, typename VisitFunction>
void ForEachEntityLink(const World& ComponentSource, JsonType& Components, VisitFunction&& Visit) {
    for (const auto& [ComponentName, Unused] : std::as_const(Components).Members()) {
        const IComponentPool* Pool = ComponentSource.FindPoolByName(ComponentName);
        auto* const Payload = Components.Find(ComponentName);
        if (Pool == nullptr || Payload == nullptr) {
            continue;
        }
        const auto VisitSlot = [&](std::string_view FieldLabel, JsonType& Slot) {
            const std::string* Text = Slot.AsString();
            core::Uuid Linked{};
            if (Text != nullptr && core::Uuid::TryParse(*Text, Linked) && Linked.IsValid()) {
                Visit(ComponentName, FieldLabel, Linked, Slot);
            }
        };
        for (const core::FieldDescriptor& Field : Pool->GetTypeDescriptor().Fields) {
            auto* const Value = Payload->Find(Field.JsonKey);
            if (Value == nullptr) {
                continue;
            }
            if (Field.Kind == core::FieldKind::Uuid) {
                VisitSlot(Field.JsonKey, *Value);
            } else if (Field.Kind == core::FieldKind::Array && Field.ElementKind == core::FieldKind::Uuid) {
                usize Index = 0;
                for (JsonType& Element : Value->Elements()) {
                    VisitSlot(std::format("{}[{}]", Field.JsonKey, Index++), Element);
                }
            }
        }
    }
}

[[nodiscard]] bool ReadEntityEntry(core::JsonObjectReader& Entry, PrefabEntity& Out) {
    std::string UuidText;
    Entry.ReadRequired("uuid", UuidText);
    Entry.Read("name", Out.Name);
    if (const core::Json* Components = Entry.Find("components")) {
        if (!Components->IsObject()) {
            Entry.Fail("components", "must be an object");
            return false;
        }
        Out.Components = *Components;
    }
    if (Entry.HasError()) {
        return false;
    }
    if (!core::Uuid::TryParse(UuidText, Out.LocalUuid) || !Out.LocalUuid.IsValid()) {
        Entry.Fail("uuid", "must be a valid uuid (every prefab entity keeps its own fixed uuid)");
        return false;
    }
    return true;
}

[[nodiscard]] core::Result<void> ReadEntities(
    const core::Json& RootJson,
    std::vector<PrefabEntity>& OutEntities,
    std::string& OutRequiredGameModule
) {
    core::JsonObjectReader Root(RootJson, "prefab");
    i32 SchemaVersion = 0;
    std::string SceneName;
    Root.ReadRequired("schema_version", SchemaVersion);
    Root.Read("scene_name", SceneName);
    Root.Read("required_game_module", OutRequiredGameModule);
    Root.ReadArray("entities", OutEntities, [](core::JsonObjectReader& Entry, PrefabEntity& Out) {
        (void)ReadEntityEntry(Entry, Out);
    });
    if (!Root.Has("entities")) {
        Root.Fail("entities", "is required (a prefab is a scene file with one root entity)");
    }
    if (core::Result<void> Read = Root.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (SchemaVersion != SceneSerializer::CurrentSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "schema_version must be {} (prefabs use the scene file format; convert with python "
                "scripts/migrate_scenes.py)",
                SceneSerializer::CurrentSchemaVersion
            )
        );
    }
    if (OutEntities.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "a prefab needs at least one entity");
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckComponents(const World& ComponentSource, const PrefabEntity& Entity) {
    if (Entity.Components.Contains(PrefabComponentName)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "{} holds a Prefab component; prefabs do not nest yet, put the parts in this prefab instead",
                DescribeEntity(Entity)
            )
        );
    }
    if (const core::Result<void> Valid =
            ComponentSource.ValidateEntityComponentsJson(EntityId{}, Entity.Components, core::FieldFlags::Serializable);
        !Valid) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{}: {}", DescribeEntity(Entity), Valid.error().Message)
        );
    }
    return {};
}

// Fills LocalParentUuid from ChildOf.parent and checks that there is one root and every chain ends in it.
[[nodiscard]] core::Result<void> LinkParents(std::vector<PrefabEntity>& Entities) {
    std::unordered_map<core::Uuid, usize, core::UuidHasher> IndexByUuid;
    for (usize Index = 0; Index < Entities.size(); ++Index) {
        if (!IndexByUuid.emplace(Entities[Index].LocalUuid, Index).second) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("uuid {} is used by two entities", Entities[Index].LocalUuid.ToString())
            );
        }
    }
    const PrefabEntity* Root = nullptr;
    for (PrefabEntity& Entity : Entities) {
        const core::Json* ChildOf = Entity.Components.Find(ChildOfComponentName);
        const core::Json* Parent = ChildOf != nullptr ? ChildOf->Find(ChildOfParentKey) : nullptr;
        const std::string* ParentText = Parent != nullptr ? Parent->AsString() : nullptr;
        if (ParentText != nullptr) {
            // ValidateEntityComponentsJson already checked the uuid form.
            (void)core::Uuid::TryParse(*ParentText, Entity.LocalParentUuid);
        }
        if (!Entity.LocalParentUuid.IsValid()) {
            if (Root != nullptr) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "{} and {} both have no ChildOf parent; a prefab has exactly one root and every other "
                        "entity names its parent",
                        DescribeEntity(*Root),
                        DescribeEntity(Entity)
                    )
                );
            }
            Root = &Entity;
        } else if (!IndexByUuid.contains(Entity.LocalParentUuid)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{} has ChildOf parent {}, which is not an entity of this prefab",
                    DescribeEntity(Entity),
                    Entity.LocalParentUuid.ToString()
                )
            );
        }
    }
    for (const PrefabEntity& Entity : Entities) {
        u32 Depth = 0;
        core::Uuid Current = Entity.LocalParentUuid;
        while (Current.IsValid()) {
            if (++Depth > World::MaxTransformParentDepth) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "{}: parent chain is longer than {} or has a cycle",
                        DescribeEntity(Entity),
                        World::MaxTransformParentDepth
                    )
                );
            }
            // Every parent was found above.
            Current = Entities[IndexByUuid.find(Current)->second].LocalParentUuid;
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckRootOnlyAndLinks(
    const World& ComponentSource,
    const std::vector<PrefabEntity>& Entities
) {
    UuidSet LocalUuids;
    for (const PrefabEntity& Entity : Entities) {
        LocalUuids.insert(Entity.LocalUuid);
    }
    for (const PrefabEntity& Entity : Entities) {
        for (const auto& [ComponentName, Payload] : Entity.Components.Members()) {
            (void)Payload;
            const IComponentPool* Pool = ComponentSource.FindPoolByName(ComponentName);
            if (Pool != nullptr && Pool->GetTypeDescriptor().RootOnly && Entity.LocalParentUuid.IsValid()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "{} has a parent but its {} component only works on the prefab's root",
                        DescribeEntity(Entity),
                        ComponentName
                    )
                );
            }
        }
        if (const std::string RuleErrors = ComponentSource.FindComponentRuleErrors(EntityId{}, Entity.Components);
            !RuleErrors.empty()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: {}", DescribeEntity(Entity), RuleErrors));
        }
        std::string LinkError;
        ForEachEntityLink(
            ComponentSource,
            Entity.Components,
            [&](std::string_view ComponentName,
                std::string_view FieldKey,
                const core::Uuid& Linked,
                const core::Json& /*Slot*/) {
                if (LinkError.empty() && !LocalUuids.contains(Linked)) {
                    LinkError = std::format(
                        "{}: {}.{} names {}, which is not an entity of this prefab (a prefab links only its own "
                        "entities)",
                        DescribeEntity(Entity),
                        ComponentName,
                        FieldKey,
                        Linked.ToString()
                    );
                }
            }
        );
        if (!LinkError.empty()) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(LinkError));
        }
    }
    return {};
}

// Root first, then breadth-first by parent; siblings keep their file order.
[[nodiscard]] std::vector<PrefabEntity> SortParentsFirst(std::vector<PrefabEntity> Entities) {
    std::vector<PrefabEntity> Sorted;
    Sorted.reserve(Entities.size());
    for (PrefabEntity& Entity : Entities) {
        if (!Entity.LocalParentUuid.IsValid()) {
            Sorted.push_back(std::move(Entity));
            break;
        }
    }
    for (usize Next = 0; Next < Sorted.size(); ++Next) {
        const core::Uuid Parent = Sorted[Next].LocalUuid;
        for (PrefabEntity& Entity : Entities) {
            if (Entity.LocalParentUuid == Parent) {
                Sorted.push_back(std::move(Entity));
            }
        }
    }
    return Sorted;
}

}  // namespace

std::string CheckPrefabPathForm(std::string_view Path) {
    // engine://local/prefabs/ holds the prefabs of gitignored local scenes (AGENTS.md rule local-only-content).
    constexpr std::array<std::string_view, 3> Folders = {
        "engine://prefabs/",
        "game://prefabs/",
        "engine://local/prefabs/"
    };
    const auto Folder = std::ranges::find_if(Folders, [Path](std::string_view Prefix) {
        return Path.starts_with(Prefix);
    });
    if (Folder == Folders.end() || !Path.ends_with(PrefabFileSuffix) ||
        Path.size() <= Folder->size() + PrefabFileSuffix.size()) {
        return std::format(
            "'{}' is not a prefab path: prefabs live in engine://prefabs/, game://prefabs/ or engine://local/prefabs/ "
            "and end in {}",
            Path,
            PrefabFileSuffix
        );
    }
    return {};
}

core::Result<PrefabTemplate> ReadPrefabJson(
    const World& ComponentSource,
    const PrefabPath& Path,
    const core::Json& RootJson
) {
    PrefabTemplate Parsed;
    Parsed.Path = Path;
    std::vector<PrefabEntity> Entities;
    if (core::Result<void> Read = ReadEntities(RootJson, Entities, Parsed.RequiredGameModule); !Read) {
        return core::Fail(std::move(Read).error());
    }
    for (const PrefabEntity& Entity : Entities) {
        if (core::Result<void> Checked = CheckComponents(ComponentSource, Entity); !Checked) {
            return core::Fail(std::move(Checked).error());
        }
    }
    if (core::Result<void> Linked = LinkParents(Entities); !Linked) {
        return core::Fail(std::move(Linked).error());
    }
    if (core::Result<void> Checked = CheckRootOnlyAndLinks(ComponentSource, Entities); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    Parsed.Entities = SortParentsFirst(std::move(Entities));
    Parsed.ContentHash = core::HashString64(core::ToCanonicalJsonText(RootJson));
    return Parsed;
}

core::Result<PrefabTemplate> ReadPrefabFile(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    const PrefabPath& Path
) {
    if (std::string FormError = CheckPrefabPathForm(Path.GetPath()); !FormError.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(FormError));
    }
    std::string Text;
    if (!Vfs.ReadText(Path.GetPath(), Text)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "prefab '{}' not found (engine:// is the root content/ folder, game:// the game's content/ folder)",
                Path.GetPath()
            )
        );
    }
    std::optional<core::Json> ParsedRootJson = core::Json::Parse(Text);
    if (!ParsedRootJson.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("prefab '{}' is not valid JSON", Path.GetPath()));
    }
    core::Result<PrefabTemplate> Read = ReadPrefabJson(ComponentSource, Path, *ParsedRootJson);
    if (!Read) {
        return core::Fail(std::move(Read).error().WithContext(std::format("prefab '{}'", Path.GetPath())));
    }
    return Read;
}

core::Uuid MakePrefabInstanceUuid(
    const core::Uuid& InstanceRootUuid,
    const PrefabTemplate& Template,
    const core::Uuid& LocalUuid
) {
    if (!Template.Entities.empty() && LocalUuid == Template.Entities.front().LocalUuid) {
        return InstanceRootUuid;
    }
    return core::Uuid::FromName(
        std::format("prefab-instance:{}/{}", InstanceRootUuid.ToString(), LocalUuid.ToString())
    );
}

core::Json MakePrefabInstanceEntities(
    const World& ComponentSource,
    const PrefabTemplate& Template,
    const core::Uuid& InstanceRootUuid
) {
    core::Json Entries = core::Json::MakeArray();
    for (const PrefabEntity& Entity : Template.Entities) {
        core::Json Components = Entity.Components;
        ForEachEntityLink(
            ComponentSource,
            Components,
            [&](std::string_view /*ComponentName*/,
                std::string_view /*FieldLabel*/,
                const core::Uuid& Linked,
                core::Json& Slot) {
                Slot = MakePrefabInstanceUuid(InstanceRootUuid, Template, Linked).ToString();
            }
        );
        Entries.PushBack(
            core::Json{
                {"uuid", MakePrefabInstanceUuid(InstanceRootUuid, Template, Entity.LocalUuid).ToString()},
                {"name", Entity.Name},
                {"components", std::move(Components)},
            }
        );
    }
    return Entries;
}

const core::TypeDescriptor& PrefabComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<PrefabComponent>("Prefab", "Root of a prefab instance: the prefab file it was spawned from")
            .Field(
                "Path",
                &PrefabComponent::Path,
                core::FieldFlags::Default,
                "engine://prefabs/... or game://prefabs/....prefab.json"
            )
            .Build();
    return Description;
}

core::Result<std::shared_ptr<const PrefabTemplate>> PrefabLibrary::Get(
    const World& ComponentSource,
    const PrefabPath& Path
) {
    if (const auto Found = Templates.find(Path.GetPath()); Found != Templates.end()) {
        return Found->second;
    }
    if (Files == nullptr) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format("prefab '{}': this world has no file system to read prefabs from", Path.GetPath())
        );
    }
    core::Result<PrefabTemplate> Loaded = ReadPrefabFile(ComponentSource, *Files, Path);
    if (!Loaded) {
        return core::Fail(std::move(Loaded).error());
    }
    std::shared_ptr<const PrefabTemplate> Shared = std::make_shared<const PrefabTemplate>(*std::move(Loaded));
    Templates.emplace(Path.GetPath(), Shared);
    NewlyReadPaths.push_back(Path.GetPath());
    return Shared;
}

namespace {

// Every instance Uuid must be free before anything is created.
[[nodiscard]] core::Result<void> CheckInstanceUuidsFree(
    const World& Target,
    const PrefabTemplate& Template,
    const core::Uuid& InstanceRootUuid,
    usize FirstEntity = 0
) {
    for (const PrefabEntity& Entity : Template.Entities | std::views::drop(FirstEntity)) {
        const core::Uuid InstanceUuid = MakePrefabInstanceUuid(InstanceRootUuid, Template, Entity.LocalUuid);
        const EntityId Existing = Target.FindEntityByUuid(InstanceUuid);
        if (Existing.IsValid()) {
            const auto* ExistingName = Target.TryGet<NameComponent>(Existing);
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "prefab '{}': uuid {} for {} is already used by entity '{}' (was this instance root spawned "
                    "twice?)",
                    Template.Path.GetPath(),
                    InstanceUuid.ToString(),
                    DescribeEntity(Entity),
                    ExistingName != nullptr ? ExistingName->Name : std::string{}
                )
            );
        }
    }
    return {};
}

// Creates entity Index of one instance (Entries from MakePrefabInstanceEntities) with its name and components and
// appends it to Created.
[[nodiscard]] core::Result<void> CreateInstanceEntity(
    World& Target,
    const PrefabTemplate& Template,
    const core::Json& Entries,
    usize Index,
    const std::string& Name,
    std::vector<EntityId>& Created
) {
    const PrefabEntity& Entity = Template.Entities[Index];
    const core::Json* Entry = Entries.Element(Index);
    core::Uuid InstanceUuid;
    (void)core::Uuid::TryParse(Entry != nullptr ? Entry->StringOr("uuid", "") : "", InstanceUuid);
    const EntityId Spawned = Target.SpawnWithUuid(Name, InstanceUuid);
    if (!Spawned.IsValid()) {
        return core::Fail(
            core::ErrorCode::Internal,
            std::format("prefab '{}': could not create {}", Template.Path.GetPath(), DescribeEntity(Entity))
        );
    }
    Created.push_back(Spawned);
    const core::Json* Components = Entry != nullptr ? Entry->Find("components") : nullptr;
    const core::Result<void> Applied = Components != nullptr
        ? Target.ApplyEntityComponentsJson(Spawned, *Components, core::FieldFlags::Serializable)
        : core::Result<void>(core::Fail(core::ErrorCode::InvalidData, ""));
    if (!Applied) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("prefab '{}': {}: {}", Template.Path.GetPath(), DescribeEntity(Entity), Applied.error().Message)
        );
    }
    return {};
}

void DespawnInReverse(World& Target, const std::vector<EntityId>& Created) {
    for (const EntityId Entity : std::ranges::reverse_view(Created)) {
        if (Target.IsAlive(Entity)) {
            (void)Target.Despawn(Entity);
        }
    }
}

}  // namespace

core::Result<void> SpawnPrefabNow(World& Target, const PendingPrefabSpawn& Spawn) {
    core::Result<std::shared_ptr<const PrefabTemplate>> Found = Target.GetPrefabs().Get(Target, Spawn.Prefab);
    if (!Found) {
        return core::Fail(std::move(Found).error());
    }
    const std::shared_ptr<const PrefabTemplate> Template = *std::move(Found);
    if (core::Result<void> Free = CheckInstanceUuidsFree(Target, *Template, Spawn.RootUuid); !Free) {
        return Free;
    }
    const core::Uuid& ParentUuid = Spawn.Options.Parent.Id;
    const core::Json Entries = MakePrefabInstanceEntities(Target, *Template, Spawn.RootUuid);
    std::vector<EntityId> Created;
    Created.reserve(Template->Entities.size());
    const auto RollBack = [&Target, &Created]() {
        DespawnInReverse(Target, Created);
    };
    for (usize Index = 0; Index < Template->Entities.size(); ++Index) {
        const std::string& Name =
            (Index == 0 && !Spawn.Options.Name.empty()) ? Spawn.Options.Name : Template->Entities[Index].Name;
        if (core::Result<void> Made = CreateInstanceEntity(Target, *Template, Entries, Index, Name, Created); !Made) {
            RollBack();
            return Made;
        }
    }

    const EntityId Root = Created.front();
    auto& RootTransform = Target.GetOrAdd<TransformComponent>(Root);
    RootTransform.Position = Spawn.Options.Position;
    RootTransform.Rotation = Spawn.Options.Rotation;
    RootTransform.Scale = Spawn.Options.Scale;
    Target.AddOrReplace<PrefabComponent>(Root, PrefabComponent{.Path = Spawn.Prefab});
    for (const std::function<void(World&, EntityId)>& Setter : Spawn.Options.RootSetters) {
        Setter(Target, Root);
    }
    // A root value set for this spawn may add a component whose required ones the prefab lacks, or one that conflicts.
    if (const std::string RuleErrors = Target.FindComponentRuleErrors(Root); !RuleErrors.empty()) {
        RollBack();
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("prefab '{}': root: {}", Template->Path.GetPath(), RuleErrors)
        );
    }
    if (ParentUuid.IsValid()) {
        if (const std::string RootOnly = Target.FindRootOnlyComponent(Root); !RootOnly.empty()) {
            RollBack();
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "prefab '{}': its root holds {}, which only a root of the world may have, so it cannot get a "
                    "parent",
                    Template->Path.GetPath(),
                    RootOnly
                )
            );
        }
        // Checked once the instance exists, so the prefab's own depth below its root counts against the limit too.
        if (const core::Result<void> Valid = Target.ValidateParent(Root, ParentUuid); !Valid) {
            RollBack();
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "prefab '{}': parent {}: {}",
                    Template->Path.GetPath(),
                    ParentUuid.ToString(),
                    Valid.error().Message
                )
            );
        }
        Target.AddOrReplace<ChildOfComponent>(Root, ChildOfComponent{.Parent = EntityRef{.Id = ParentUuid}});
    }
    return {};
}

bool IsReferenceField(const World& Source, std::string_view Component, std::string_view JsonKey) {
    const IComponentPool* const Pool = Source.FindPoolByName(Component);
    if (Pool == nullptr) {
        return false;
    }
    const std::vector<core::FieldDescriptor>& Fields = Pool->GetTypeDescriptor().Fields;
    return std::ranges::any_of(Fields, [JsonKey](const core::FieldDescriptor& Field) {
        return Field.JsonKey == JsonKey && Field.Kind == core::FieldKind::Uuid;
    });
}

core::Json TakeSceneReferences(core::Json& Components) {
    core::Json References = core::Json::MakeObject();
    std::vector<std::string> Moved;
    for (const auto& [ComponentName, Value] : std::as_const(Components).Members()) {
        if (std::ranges::find(PrefabInstanceRootComponents, ComponentName) == PrefabInstanceRootComponents.end()) {
            References[ComponentName] = Value;
            Moved.push_back(ComponentName);
        }
    }
    for (const std::string& ComponentName : Moved) {
        (void)Components.Erase(ComponentName);
    }
    return References;
}

core::Result<void> ExpandPrefabInstance(World& Target, EntityId Root, const core::Json& SceneReferences) {
    const auto* const Marker = std::as_const(Target).TryGet<PrefabComponent>(Root);
    if (Marker == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "entity has no Prefab component");
    }
    const core::Uuid RootUuid = Target.GetUuid(Root);
    core::Result<std::shared_ptr<const PrefabTemplate>> Found = Target.GetPrefabs().Get(Target, Marker->Path);
    if (!Found) {
        return core::Fail(std::move(Found).error());
    }
    const std::shared_ptr<const PrefabTemplate> Template = *std::move(Found);
    if (core::Result<void> Free = CheckInstanceUuidsFree(Target, *Template, RootUuid, 1u); !Free) {
        return Free;
    }
    const core::Json Entries = MakePrefabInstanceEntities(Target, *Template, RootUuid);
    // The root's own values come from the prefab; its placement and parent stay as the scene wrote them.
    const core::Json* const RootEntry = Entries.Element(0);
    const core::Json* const RootFound = RootEntry != nullptr ? RootEntry->Find("components") : nullptr;
    core::Json RootComponents = RootFound != nullptr ? *RootFound : core::Json::MakeObject();
    (void)RootComponents.Erase("ChildOf");
    if (core::Json* const Transform = RootComponents.Contains("Transform") ? &RootComponents["Transform"] : nullptr;
        Transform != nullptr && Transform->IsObject()) {
        for (const char* const Key : {"position", "rotation", "scale"}) {
            (void)Transform->Erase(Key);
        }
    }
    if (const core::Result<void> Applied =
            Target.ApplyEntityComponentsJson(Root, RootComponents, core::FieldFlags::Serializable);
        !Applied) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("prefab '{}': root: {}", Template->Path.GetPath(), Applied.error().Message)
        );
    }
    if (const core::Result<void> Linked =
            Target.ApplyEntityComponentsJson(Root, SceneReferences, core::FieldFlags::Serializable);
        !Linked) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("prefab '{}': scene references: {}", Template->Path.GetPath(), Linked.error().Message)
        );
    }
    std::vector<EntityId> Created;
    for (usize Index = 1; Index < Template->Entities.size(); ++Index) {
        if (core::Result<void> Made =
                CreateInstanceEntity(Target, *Template, Entries, Index, Template->Entities[Index].Name, Created);
            !Made) {
            DespawnInReverse(Target, Created);
            return Made;
        }
    }
    return {};
}

std::vector<core::Uuid> ListPrefabInstanceMembers(const World& Source, EntityId Root) {
    std::vector<core::Uuid> Members;
    const auto* const Marker = Source.TryGet<PrefabComponent>(Root);
    const std::shared_ptr<const PrefabTemplate> Template =
        Marker != nullptr ? Source.GetPrefabs().Find(Marker->Path) : nullptr;
    if (Template == nullptr) {
        return Members;
    }
    const core::Uuid RootUuid = Source.GetUuid(Root);
    for (const PrefabEntity& Entity : Template->Entities | std::views::drop(1)) {
        Members.push_back(MakePrefabInstanceUuid(RootUuid, *Template, Entity.LocalUuid));
    }
    return Members;
}

std::vector<PrefabPath> ListPrefabPaths(const platform::VirtualFileSystem& Vfs) {
    std::vector<PrefabPath> Paths;
    for (const std::string_view Folder : {"engine://prefabs", "game://prefabs"}) {
        for (std::string& Path : Vfs.ListFiles(Folder, PrefabFileSuffix, true)) {
            Paths.emplace_back(std::move(Path));
        }
    }
    return Paths;
}

EntityRef Commands::SpawnPrefab(const PrefabPath& Prefab, PrefabSpawnOptions Options) {
    const core::Uuid RootUuid = Owner->TakeSeededUuid();
    PendingPrefabSpawns.push_back(
        PendingPrefabSpawn{.Prefab = Prefab, .RootUuid = RootUuid, .Options = std::move(Options)}
    );
    return EntityRef{.Id = RootUuid, .Entity = EntityId{}};
}
}  // namespace plana::world

namespace plana::core {

Result<world::PrefabPath> FieldCodec<world::PrefabPath>::FromJson(const core::Json& Json) {
    const std::string* Text = Json.AsString();
    if (Text == nullptr) {
        return Fail(ErrorCode::InvalidData, "expected a prefab path string");
    }
    if (!Text->empty()) {
        if (std::string FormError = world::CheckPrefabPathForm(*Text); !FormError.empty()) {
            return Fail(ErrorCode::InvalidData, std::move(FormError));
        }
    }
    return world::PrefabPath(*Text);
}

}  // namespace plana::core
