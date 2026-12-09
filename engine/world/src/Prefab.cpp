#include "plana/world/Prefab.h"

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
    Entry.Read("tag", Out.Tag);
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

[[nodiscard]] bool ReadEntities(
    const core::Json& RootJson,
    std::vector<PrefabEntity>& OutEntities,
    std::string& OutRequiredGameModule,
    std::string& OutError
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
    if (!Root.Finish(OutError)) {
        return false;
    }
    if (SchemaVersion != SceneSerializer::CurrentSchemaVersion) {
        OutError = std::format(
            "schema_version must be {} (prefabs use the scene file format; convert with python "
            "scripts/migrate_scenes.py)",
            SceneSerializer::CurrentSchemaVersion
        );
        return false;
    }
    if (OutEntities.empty()) {
        OutError = "a prefab needs at least one entity";
        return false;
    }
    return true;
}

[[nodiscard]] bool CheckComponents(const World& ComponentSource, const PrefabEntity& Entity, std::string& OutError) {
    if (Entity.Components.Contains(PrefabComponentName)) {
        OutError = std::format(
            "{} holds a Prefab component; prefabs do not nest yet, put the parts in this prefab instead",
            DescribeEntity(Entity)
        );
        return false;
    }
    std::string ComponentError;
    if (!ComponentSource.ValidateEntityComponentsJson(
            EntityId{},
            Entity.Components,
            ComponentError,
            core::FieldFlags::Serializable
        )) {
        OutError = std::format("{}: {}", DescribeEntity(Entity), ComponentError);
        return false;
    }
    return true;
}

// Fills LocalParentUuid from ChildOf.parent and checks that there is one root and every chain ends in it.
[[nodiscard]] bool LinkParents(std::vector<PrefabEntity>& Entities, std::string& OutError) {
    std::unordered_map<core::Uuid, usize, core::UuidHasher> IndexByUuid;
    for (usize Index = 0; Index < Entities.size(); ++Index) {
        if (!IndexByUuid.emplace(Entities[Index].LocalUuid, Index).second) {
            OutError = std::format("uuid {} is used by two entities", Entities[Index].LocalUuid.ToString());
            return false;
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
                OutError = std::format(
                    "{} and {} both have no ChildOf parent; a prefab has exactly one root and every other "
                    "entity names its parent",
                    DescribeEntity(*Root),
                    DescribeEntity(Entity)
                );
                return false;
            }
            Root = &Entity;
        } else if (!IndexByUuid.contains(Entity.LocalParentUuid)) {
            OutError = std::format(
                "{} has ChildOf parent {}, which is not an entity of this prefab",
                DescribeEntity(Entity),
                Entity.LocalParentUuid.ToString()
            );
            return false;
        }
    }
    for (const PrefabEntity& Entity : Entities) {
        u32 Depth = 0;
        core::Uuid Current = Entity.LocalParentUuid;
        while (Current.IsValid()) {
            if (++Depth > World::MaxTransformParentDepth) {
                OutError = std::format(
                    "{}: parent chain is longer than {} or has a cycle",
                    DescribeEntity(Entity),
                    World::MaxTransformParentDepth
                );
                return false;
            }
            // Every parent was found above.
            Current = Entities[IndexByUuid.find(Current)->second].LocalParentUuid;
        }
    }
    return true;
}

[[nodiscard]] bool CheckRootOnlyAndLinks(
    const World& ComponentSource,
    const std::vector<PrefabEntity>& Entities,
    std::string& OutError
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
                OutError = std::format(
                    "{} has a parent but its {} component only works on the prefab's root",
                    DescribeEntity(Entity),
                    ComponentName
                );
                return false;
            }
        }
        if (const std::string RuleErrors = ComponentSource.FindComponentRuleErrors(EntityId{}, Entity.Components);
            !RuleErrors.empty()) {
            OutError = std::format("{}: {}", DescribeEntity(Entity), RuleErrors);
            return false;
        }
        ForEachEntityLink(
            ComponentSource,
            Entity.Components,
            [&](std::string_view ComponentName,
                std::string_view FieldKey,
                const core::Uuid& Linked,
                const core::Json& /*Slot*/) {
                if (OutError.empty() && !LocalUuids.contains(Linked)) {
                    OutError = std::format(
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
        if (!OutError.empty()) {
            return false;
        }
    }
    return true;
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
    constexpr std::string_view EnginePrefix = "engine://prefabs/";
    constexpr std::string_view GamePrefix = "game://prefabs/";
    const bool InPrefabsFolder = Path.starts_with(EnginePrefix) || Path.starts_with(GamePrefix);
    const usize PrefixSize = Path.starts_with(EnginePrefix) ? EnginePrefix.size() : GamePrefix.size();
    if (!InPrefabsFolder || !Path.ends_with(PrefabFileSuffix) || Path.size() <= PrefixSize + PrefabFileSuffix.size()) {
        return std::format(
            "'{}' is not a prefab path: prefabs live in engine://prefabs/ or game://prefabs/ and end in {}",
            Path,
            PrefabFileSuffix
        );
    }
    return {};
}

bool ReadPrefabJson(
    const World& ComponentSource,
    const PrefabPath& Path,
    const core::Json& RootJson,
    PrefabTemplate& OutTemplate,
    std::string& OutError
) {
    PrefabTemplate Parsed;
    Parsed.Path = Path;
    std::vector<PrefabEntity> Entities;
    if (!ReadEntities(RootJson, Entities, Parsed.RequiredGameModule, OutError)) {
        return false;
    }
    for (const PrefabEntity& Entity : Entities) {
        if (!CheckComponents(ComponentSource, Entity, OutError)) {
            return false;
        }
    }
    if (!LinkParents(Entities, OutError) || !CheckRootOnlyAndLinks(ComponentSource, Entities, OutError)) {
        return false;
    }
    Parsed.Entities = SortParentsFirst(std::move(Entities));
    Parsed.ContentHash = core::HashString64(core::ToCanonicalJsonText(RootJson));
    OutTemplate = std::move(Parsed);
    return true;
}

bool ReadPrefabFile(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    const PrefabPath& Path,
    PrefabTemplate& OutTemplate,
    std::string& OutError
) {
    if (std::string FormError = CheckPrefabPathForm(Path.GetPath()); !FormError.empty()) {
        OutError = std::move(FormError);
        return false;
    }
    std::string Text;
    if (!Vfs.ReadText(Path.GetPath(), Text)) {
        OutError = std::format(
            "prefab '{}' not found (engine:// is the root content/ folder, game:// the game's content/ folder)",
            Path.GetPath()
        );
        return false;
    }
    std::optional<core::Json> ParsedRootJson = core::Json::Parse(Text);
    if (!ParsedRootJson.has_value()) {
        OutError = std::format("prefab '{}' is not valid JSON", Path.GetPath());
        return false;
    }
    const core::Json& RootJson = *ParsedRootJson;
    std::string Error;
    if (!ReadPrefabJson(ComponentSource, Path, RootJson, OutTemplate, Error)) {
        OutError = std::format("prefab '{}': {}", Path.GetPath(), Error);
        return false;
    }
    return true;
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
                {"tag", Entity.Tag},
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

std::shared_ptr<const PrefabTemplate> PrefabLibrary::Get(
    const World& ComponentSource,
    const PrefabPath& Path,
    std::string& OutError
) {
    if (const auto Found = Templates.find(Path.GetPath()); Found != Templates.end()) {
        return Found->second;
    }
    if (Files == nullptr) {
        OutError = std::format("prefab '{}': this world has no file system to read prefabs from", Path.GetPath());
        return nullptr;
    }
    auto Loaded = std::make_shared<PrefabTemplate>();
    if (!ReadPrefabFile(ComponentSource, *Files, Path, *Loaded, OutError)) {
        return nullptr;
    }
    std::shared_ptr<const PrefabTemplate> Shared = std::move(Loaded);
    Templates.emplace(Path.GetPath(), Shared);
    NewlyReadPaths.push_back(Path.GetPath());
    return Shared;
}

namespace {

// Every instance Uuid must be free before anything is created.
[[nodiscard]] bool CheckInstanceUuidsFree(
    const World& Target,
    const PrefabTemplate& Template,
    const core::Uuid& InstanceRootUuid,
    std::string& OutError,
    usize FirstEntity = 0
) {
    for (const PrefabEntity& Entity : Template.Entities | std::views::drop(FirstEntity)) {
        const core::Uuid InstanceUuid = MakePrefabInstanceUuid(InstanceRootUuid, Template, Entity.LocalUuid);
        const EntityId Existing = Target.FindEntityByUuid(InstanceUuid);
        if (Existing.IsValid()) {
            const auto* ExistingName = Target.TryGet<NameComponent>(Existing);
            OutError = std::format(
                "prefab '{}': uuid {} for {} is already used by entity '{}' (was this instance root spawned twice?)",
                Template.Path.GetPath(),
                InstanceUuid.ToString(),
                DescribeEntity(Entity),
                ExistingName != nullptr ? ExistingName->Name : std::string{}
            );
            return false;
        }
    }
    return true;
}

// Creates entity Index of one instance (Entries from MakePrefabInstanceEntities) with its name and components and
// appends it to Created; false with OutError when it cannot.
[[nodiscard]] bool CreateInstanceEntity(
    World& Target,
    const PrefabTemplate& Template,
    const core::Json& Entries,
    usize Index,
    const std::string& Name,
    std::vector<EntityId>& Created,
    std::string& OutError
) {
    const PrefabEntity& Entity = Template.Entities[Index];
    const core::Json* Entry = Entries.Element(Index);
    core::Uuid InstanceUuid;
    (void)core::Uuid::TryParse(Entry != nullptr ? Entry->StringOr("uuid", "") : "", InstanceUuid);
    const EntityId Spawned = Target.SpawnWithUuid(Name, InstanceUuid);
    if (!Spawned.IsValid()) {
        OutError = std::format("prefab '{}': could not create {}", Template.Path.GetPath(), DescribeEntity(Entity));
        return false;
    }
    Created.push_back(Spawned);
    if (!Name.empty() || !Entity.Tag.empty()) {
        auto& EntityName = Target.AddOrReplace<NameComponent>(Spawned);
        EntityName.Name = Name;
        EntityName.Tag = Entity.Tag;
    }
    const core::Json* Components = Entry != nullptr ? Entry->Find("components") : nullptr;
    std::string ComponentError;
    if (Components == nullptr ||
        !Target.ApplyEntityComponentsJson(Spawned, *Components, ComponentError, core::FieldFlags::Serializable)) {
        OutError = std::format("prefab '{}': {}: {}", Template.Path.GetPath(), DescribeEntity(Entity), ComponentError);
        return false;
    }
    return true;
}

void DespawnInReverse(World& Target, const std::vector<EntityId>& Created) {
    for (const EntityId Entity : std::ranges::reverse_view(Created)) {
        if (Target.IsAlive(Entity)) {
            (void)Target.Despawn(Entity);
        }
    }
}

}  // namespace

bool SpawnPrefabNow(World& Target, const PendingPrefabSpawn& Spawn, std::string& OutError) {
    const std::shared_ptr<const PrefabTemplate> Template = Target.GetPrefabs().Get(Target, Spawn.Prefab, OutError);
    if (Template == nullptr || !CheckInstanceUuidsFree(Target, *Template, Spawn.RootUuid, OutError)) {
        return false;
    }
    const core::Uuid& ParentUuid = Spawn.Options.Parent.Id;
    if (ParentUuid.IsValid() && !Target.ValidateParent(EntityId{}, ParentUuid, OutError)) {
        OutError = std::format("prefab '{}': parent {}: {}", Template->Path.GetPath(), ParentUuid.ToString(), OutError);
        return false;
    }
    const core::Json Entries = MakePrefabInstanceEntities(Target, *Template, Spawn.RootUuid);
    std::vector<EntityId> Created;
    Created.reserve(Template->Entities.size());
    const auto RollBack = [&Target, &Created]() {
        DespawnInReverse(Target, Created);
    };
    for (usize Index = 0; Index < Template->Entities.size(); ++Index) {
        const std::string& Name =
            (Index == 0 && !Spawn.Options.Name.empty()) ? Spawn.Options.Name : Template->Entities[Index].Name;
        if (!CreateInstanceEntity(Target, *Template, Entries, Index, Name, Created, OutError)) {
            RollBack();
            return false;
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
        OutError = std::format("prefab '{}': root: {}", Template->Path.GetPath(), RuleErrors);
        RollBack();
        return false;
    }
    if (ParentUuid.IsValid()) {
        if (const std::string RootOnly = Target.FindRootOnlyComponent(Root); !RootOnly.empty()) {
            OutError = std::format(
                "prefab '{}': its root holds {}, which only a root of the world may have, so it cannot get a parent",
                Template->Path.GetPath(),
                RootOnly
            );
            RollBack();
            return false;
        }
        Target.AddOrReplace<ChildOfComponent>(Root, ChildOfComponent{.Parent = EntityRef{.Id = ParentUuid}});
    }
    return true;
}

bool ExpandPrefabInstance(World& Target, EntityId Root, std::string& OutError) {
    const auto* const Marker = std::as_const(Target).TryGet<PrefabComponent>(Root);
    if (Marker == nullptr) {
        OutError = "entity has no Prefab component";
        return false;
    }
    const core::Uuid RootUuid = Target.GetUuid(Root);
    const std::shared_ptr<const PrefabTemplate> Template = Target.GetPrefabs().Get(Target, Marker->Path, OutError);
    if (Template == nullptr || !CheckInstanceUuidsFree(Target, *Template, RootUuid, OutError, 1u)) {
        return false;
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
    std::string ComponentError;
    if (!Target.ApplyEntityComponentsJson(Root, RootComponents, ComponentError, core::FieldFlags::Serializable)) {
        OutError = std::format("prefab '{}': root: {}", Template->Path.GetPath(), ComponentError);
        return false;
    }
    std::vector<EntityId> Created;
    for (usize Index = 1; Index < Template->Entities.size(); ++Index) {
        if (!CreateInstanceEntity(
                Target,
                *Template,
                Entries,
                Index,
                Template->Entities[Index].Name,
                Created,
                OutError
            )) {
            DespawnInReverse(Target, Created);
            return false;
        }
    }
    return true;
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

bool FieldCodec<world::PrefabPath>::FromJson(
    const core::Json& Json,
    world::PrefabPath& OutValue,
    std::string& OutError
) {
    const std::string* Text = Json.AsString();
    if (Text == nullptr) {
        OutError = "expected a prefab path string";
        return false;
    }
    if (!Text->empty()) {
        if (std::string FormError = world::CheckPrefabPathForm(*Text); !FormError.empty()) {
            OutError = std::move(FormError);
            return false;
        }
    }
    OutValue = world::PrefabPath(*Text);
    return true;
}

}  // namespace plana::core
