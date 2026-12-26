#include "plana/world/Prefab.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "PrefabVariant.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/PathText.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/EntityLinks.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

constexpr std::string_view PrefabComponentName = "Prefab";
constexpr std::string_view ChildOfComponentName = "ChildOf";
constexpr std::string_view ChildOfParentKey = "parent";

using UuidSet = std::unordered_set<core::Uuid, core::UuidHasher>;

[[nodiscard]] std::string DescribeEntity(const PrefabEntity& Entity) {
    if (Entity.Name.empty()) {
        return std::format("entity {}", Entity.LocalUuid.ToString());
    }
    return std::format("entity '{}' ({})", Entity.Name, Entity.LocalUuid.ToString());
}

[[nodiscard]] std::optional<core::Uuid> ParseSetLink(const core::Json& Slot) {
    const std::string* const Text = Slot.AsString();
    const std::optional<core::Uuid> Linked = Text != nullptr ? core::Uuid::Parse(*Text) : std::nullopt;
    return Linked.has_value() && Linked->IsValid() ? Linked : std::nullopt;
}

void ReadEntityEntry(core::JsonObjectReader& Entry, PrefabEntity& Out) {
    std::string UuidText;
    Entry.ReadRequired("uuid", UuidText);
    Entry.Read("name", Out.Name);
    if (const core::Json* Components = Entry.Take("components")) {
        if (!Components->IsObject()) {
            Entry.Fail("components", "must be an object");
            return;
        }
        Out.Components = *Components;
    }
    Out.LocalUuid = core::Uuid::Parse(UuidText).value_or(core::Uuid{});
    if (!Entry.HasError() && !Out.LocalUuid.IsValid()) {
        Entry.Fail("uuid", "must be a valid uuid (every prefab entity keeps its own fixed uuid)");
    }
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
    Root.ReadRequiredArray("entities", OutEntities, ReadEntityEntry);
    if (core::Result<void> Read = Root.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (SchemaVersion != SceneSerializer::CurrentSchemaVersion) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "schema_version must be {} (prefabs use the scene file format; convert with python "
                "scripts/content/migrate_scenes.py)",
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
            ComponentSource.ValidateEntityComponentsJson(EntityId{}, Entity.Components, core::FieldFilter::Saved);
        !Valid) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{}: {}", DescribeEntity(Entity), Valid.error().Message)
        );
    }
    return {};
}

// Returns how many levels of descendants the root has.
[[nodiscard]] core::Result<u32> LinkParents(std::vector<PrefabEntity>& Entities) {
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
        const std::optional<core::Uuid> ParentUuid =
            ParentText != nullptr ? core::Uuid::Parse(*ParentText) : std::nullopt;
        if (!ParentUuid.has_value()) {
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
            continue;
        }
        Entity.LocalParentUuid = *ParentUuid;
        if (!IndexByUuid.contains(Entity.LocalParentUuid)) {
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
    u32 Height = 0;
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
            Current = Entities[IndexByUuid.find(Current)->second].LocalParentUuid;
        }
        Height = std::max(Height, Depth);
    }
    return Height;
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
        if (const std::string RootOnly = ComponentSource.FindRootOnlyComponent(Entity.Components);
            !RootOnly.empty() && Entity.LocalParentUuid.IsValid()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{} has a parent but its {} component only works on the prefab's root",
                    DescribeEntity(Entity),
                    RootOnly
                )
            );
        }
        if (const std::string RuleErrors = ComponentSource.FindComponentRuleErrors(EntityId{}, Entity.Components);
            !RuleErrors.empty()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: {}", DescribeEntity(Entity), RuleErrors));
        }
        std::string LinkError;
        ForEachEntityLink(
            ComponentSource,
            Entity.Components,
            [&](std::string_view ComponentName, std::string_view FieldLabel, const core::Json& Slot) {
                const std::optional<core::Uuid> Linked = ParseSetLink(Slot);
                if (LinkError.empty() && Linked && !LocalUuids.contains(*Linked)) {
                    LinkError = std::format(
                        "{}: {}.{} names {}, which is not an entity of this prefab (a prefab links only its own "
                        "entities)",
                        DescribeEntity(Entity),
                        ComponentName,
                        FieldLabel,
                        Linked->ToString()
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

core::Result<PrefabTemplate> CheckWholePrefab(
    const World& ComponentSource,
    const core::PrefabPath& Path,
    WholePrefab Whole
) {
    const core::Json& RootJson = Whole.Document;
    PrefabTemplate Parsed;
    Parsed.Path = Path;
    Parsed.Bases = std::move(Whole.Bases);
    std::vector<PrefabEntity> Entities;
    if (core::Result<void> Read = ReadEntities(RootJson, Entities, Parsed.RequiredGameModule); !Read) {
        return core::Fail(std::move(Read).error());
    }
    for (const PrefabEntity& Entity : Entities) {
        if (core::Result<void> Checked = CheckComponents(ComponentSource, Entity); !Checked) {
            return core::Fail(std::move(Checked).error());
        }
    }
    core::Result<u32> Height = LinkParents(Entities);
    if (!Height) {
        return core::Fail(std::move(Height).error());
    }
    Parsed.Height = *Height;
    if (core::Result<void> Checked = CheckRootOnlyAndLinks(ComponentSource, Entities); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    Parsed.Entities = SortParentsFirst(std::move(Entities));
    Parsed.ContentHash = core::HashString64(core::ToCanonicalJsonText(RootJson));
    return Parsed;
}

core::Result<PrefabTemplate> ReadPrefabJson(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Path,
    const core::Json& FileJson
) {
    return ReadTemplate(ComponentSource, MakePrefabFileReader(Files), Path, FileJson);
}

core::Result<PrefabTemplate> ReadPrefabFile(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    const core::PrefabPath& Path
) {
    if (core::Result<void> Checked = core::CheckAssetPathForm(core::AssetPathKind::Prefab, Path.GetPath()); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    const core::Result<core::Json> Root = Vfs.ReadJson(Path.GetPath());
    if (!Root && Root.error().Code == core::ErrorCode::NotFound) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "prefab '{}' not found (engine:// is the root content/ folder, game:// the game's content/ folder)",
                Path.GetPath()
            )
        );
    }
    if (!Root) {
        return core::Fail(Root.error().WithContext("prefab"));
    }
    core::Result<PrefabTemplate> Read = ReadPrefabJson(ComponentSource, Vfs, Path, *Root);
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

core::Json MakePrefabInstanceComponents(
    const World& ComponentSource,
    const PrefabTemplate& Template,
    const PrefabEntity& Entity,
    const core::Uuid& InstanceRootUuid
) {
    core::Json Components = Entity.Components;
    ForEachEntityLink(ComponentSource, Components, [&](std::string_view, std::string_view, core::Json& Slot) {
        if (const std::optional<core::Uuid> Linked = ParseSetLink(Slot)) {
            Slot = MakePrefabInstanceUuid(InstanceRootUuid, Template, *Linked).ToString();
        }
    });
    return Components;
}

std::vector<PrefabInstanceEntity> MakePrefabInstanceEntities(
    const World& ComponentSource,
    const PrefabTemplate& Template,
    const core::Uuid& InstanceRootUuid
) {
    std::vector<PrefabInstanceEntity> Instance;
    Instance.reserve(Template.Entities.size());
    for (const PrefabEntity& Entity : Template.Entities) {
        Instance.push_back(
            PrefabInstanceEntity{
                .Id = MakePrefabInstanceUuid(InstanceRootUuid, Template, Entity.LocalUuid),
                .Name = Entity.Name,
                .Components = MakePrefabInstanceComponents(ComponentSource, Template, Entity, InstanceRootUuid),
            }
        );
    }
    return Instance;
}

const core::TypeDescriptor& PrefabComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<PrefabComponent>("Root of a prefab instance: the prefab file it was spawned from")
            .Field("Path", &PrefabComponent::Path)
            .Describe("engine://prefabs/... or game://prefabs/....prefab.json")
            .MarkFixedAtSpawn()
            .Build();
    return Description;
}

bool PrefabLibrary::Contains(std::string_view Path) const {
    return Templates.contains(Path) ||
        std::ranges::any_of(Templates | std::views::values, [Path](const auto& Template) {
               return std::ranges::contains(Template->Bases, Path, &core::PrefabPath::GetPath);
           });
}

core::Result<std::shared_ptr<const PrefabTemplate>> PrefabLibrary::GetOrLoad(
    const World& ComponentSource,
    const core::PrefabPath& Path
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
    for (const core::PrefabPath& Base : Shared->Bases) {
        NewlyReadPaths.push_back(Base.GetPath());
    }
    return Shared;
}

namespace {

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

[[nodiscard]] core::Result<EntityId> CreateInstanceEntity(
    World& Target,
    const PrefabInstanceEntity& Entity,
    const std::string& Name
) {
    const EntityId Spawned = Target.SpawnWithUuid(Name, Entity.Id);
    if (!Spawned.IsValid()) {
        return core::Fail(core::ErrorCode::Internal, std::format("could not create entity '{}'", Entity.Name));
    }
    if (const core::Result<void> Applied =
            Target.ApplyEntityComponentsJson(Spawned, Entity.Components, core::FieldFilter::Saved);
        !Applied) {
        Target.Despawn(Spawned);
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("entity '{}' ({}): {}", Entity.Name, Entity.Id.ToString(), Applied.error().Message)
        );
    }
    return Spawned;
}

void DespawnInReverse(World& Target, const std::vector<EntityId>& Created) {
    for (const EntityId Entity : std::ranges::reverse_view(Created)) {
        if (Target.IsAlive(Entity)) {
            Target.Despawn(Entity);
        }
    }
}

}  // namespace

core::Result<void> SpawnPrefabNow(World& Target, const PendingPrefabSpawn& Spawn) {
    core::Result<std::shared_ptr<const PrefabTemplate>> Found = Target.GetPrefabs().GetOrLoad(Target, Spawn.Prefab);
    if (!Found) {
        return core::Fail(std::move(Found).error());
    }
    const std::shared_ptr<const PrefabTemplate> Template = *std::move(Found);
    if (core::Result<void> Free = CheckInstanceUuidsFree(Target, *Template, Spawn.RootUuid); !Free) {
        return Free;
    }
    const core::Uuid& ParentUuid = Spawn.Options.Parent.Id;
    if (const core::Result<void> Valid = Target.ValidateParentOfNewEntity(ParentUuid, Template->Height); !Valid) {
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
    const std::vector<PrefabInstanceEntity> Entities = MakePrefabInstanceEntities(Target, *Template, Spawn.RootUuid);
    std::vector<EntityId> Created;
    Created.reserve(Template->Entities.size());
    const auto RollBack = [&Target, &Created]() {
        DespawnInReverse(Target, Created);
    };
    for (const PrefabInstanceEntity& Entity : Entities) {
        const bool Renamed = Created.empty() && !Spawn.Options.Name.empty();
        core::Result<EntityId> Made = CreateInstanceEntity(Target, Entity, Renamed ? Spawn.Options.Name : Entity.Name);
        if (!Made) {
            RollBack();
            return core::Fail(
                std::move(Made).error().WithContext(std::format("prefab '{}'", Template->Path.GetPath()))
            );
        }
        Created.push_back(*Made);
    }

    const EntityId Root = Created.front();
    auto RootTransform = Target.GetOrAdd<TransformComponent>(Root);
    RootTransform.Position = Spawn.Options.Position;
    RootTransform.Rotation = Spawn.Options.Rotation.value_or(RootTransform.Rotation);
    RootTransform.Scale = Spawn.Options.Scale.value_or(RootTransform.Scale);
    Target.Set(Root, RootTransform);
    Target.AddOrReplace<PrefabComponent>(Root, PrefabComponent{.Path = Spawn.Prefab});
    for (const std::function<void(World&, EntityId)>& Setter : Spawn.Options.RootSetters) {
        Setter(Target, Root);
    }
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
        Target.AddOrReplace<ChildOfComponent>(Root, ChildOfComponent{.Parent = EntityRef{.Id = ParentUuid}});
    }
    return {};
}

namespace {

[[nodiscard]] core::Result<void> FailAsParented(
    const World& Source,
    EntityId Root,
    const core::PrefabPath& Prefab,
    std::string_view RootOnly
) {
    const auto* const Name = Source.TryGet<NameComponent>(Root);
    return core::Fail(
        core::ErrorCode::Refused,
        std::format(
            "{} only works on an entity without a parent, and instance '{}' ({}) of prefab '{}' has one",
            RootOnly,
            Name != nullptr ? Name->Name : std::string{},
            Source.GetUuid(Root).ToString(),
            Prefab.GetPath()
        )
    );
}

}  // namespace

core::Result<void> CheckInstancesCanHold(
    const World& Source,
    const core::PrefabPath& Prefab,
    const core::Json& RootComponents
) {
    const std::string RootOnly = Source.FindRootOnlyComponent(RootComponents);
    if (RootOnly.empty()) {
        return {};
    }
    core::Result<void> Checked;
    Source.Each<PrefabComponent, ChildOfComponent>(
        [&](EntityId Root, const PrefabComponent& Marker, const ChildOfComponent& ChildOf) {
            if (Checked && Marker.Path == Prefab && ChildOf.Parent.IsSet()) {
                Checked = FailAsParented(Source, Root, Prefab, RootOnly);
            }
        }
    );
    return Checked;
}

bool IsReferenceField(const World& Source, std::string_view Component, std::string_view JsonKey) {
    const IComponentPool* const Pool = Source.FindPoolByName(Component);
    if (Pool == nullptr) {
        return false;
    }
    const std::vector<core::FieldDescriptor>& Fields = Pool->GetTypeDescriptor().Fields;
    return std::ranges::any_of(Fields, [JsonKey](const core::FieldDescriptor& Field) {
        return Field.JsonKey == JsonKey && HoldsEntityLinks(Field);
    });
}

void ErasePlacement(core::Json& Transform) {
    for (const char* const Key : {"position", "rotation", "scale"}) {
        Transform.Erase(Key);
    }
}

core::Json TakeSceneReferences(core::Json& Components) {
    core::Json References = core::Json::MakeObject();
    std::vector<std::string> Moved;
    for (const auto& [ComponentName, Value] : std::as_const(Components).Members()) {
        if (!IsPrefabInstanceRootComponent(ComponentName)) {
            References[ComponentName] = Value;
            Moved.push_back(ComponentName);
        }
    }
    for (const std::string& ComponentName : Moved) {
        Components.Erase(ComponentName);
    }
    return References;
}

core::Result<void> ExpandPrefabInstance(World& Target, EntityId Root, const core::Json& SceneReferences) {
    const auto* const Marker = std::as_const(Target).TryGet<PrefabComponent>(Root);
    if (Marker == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "entity has no Prefab component");
    }
    const core::Uuid RootUuid = Target.GetUuid(Root);
    core::Result<std::shared_ptr<const PrefabTemplate>> Found = Target.GetPrefabs().GetOrLoad(Target, Marker->Path);
    if (!Found) {
        return core::Fail(std::move(Found).error());
    }
    const std::shared_ptr<const PrefabTemplate> Template = *std::move(Found);
    if (core::Result<void> Free = CheckInstanceUuidsFree(Target, *Template, RootUuid, 1u); !Free) {
        return Free;
    }
    const std::string RootOnly = Target.FindRootOnlyComponent(Template->Entities.front().Components);
    if (const auto* const ChildOf = std::as_const(Target).TryGet<ChildOfComponent>(Root);
        !RootOnly.empty() && ChildOf != nullptr && ChildOf->Parent.IsSet()) {
        return FailAsParented(Target, Root, Template->Path, RootOnly);
    }
    std::vector<PrefabInstanceEntity> Entities = MakePrefabInstanceEntities(Target, *Template, RootUuid);
    core::Json& RootComponents = Entities.front().Components;
    RootComponents.Erase(std::string(ChildOfComponentName));
    if (core::Json* const Transform = RootComponents.Find("Transform")) {
        ErasePlacement(*Transform);
    }
    if (const core::Result<void> Applied =
            Target.ApplyEntityComponentsJson(Root, RootComponents, core::FieldFilter::Saved);
        !Applied) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("prefab '{}': root: {}", Template->Path.GetPath(), Applied.error().Message)
        );
    }
    if (const core::Result<void> Linked =
            Target.ApplyEntityComponentsJson(Root, SceneReferences, core::FieldFilter::Saved);
        !Linked) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("prefab '{}': scene references: {}", Template->Path.GetPath(), Linked.error().Message)
        );
    }
    std::vector<EntityId> Created;
    for (const PrefabInstanceEntity& Entity : Entities | std::views::drop(1)) {
        core::Result<EntityId> Made = CreateInstanceEntity(Target, Entity, Entity.Name);
        if (!Made) {
            DespawnInReverse(Target, Created);
            return core::Fail(
                std::move(Made).error().WithContext(std::format("prefab '{}'", Template->Path.GetPath()))
            );
        }
        Created.push_back(*Made);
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

std::vector<core::PrefabPath> ListPrefabPaths(const platform::VirtualFileSystem& Vfs) {
    std::vector<core::PrefabPath> Paths;
    for (const std::string_view Folder : {"engine://prefabs", "engine://local/prefabs", "game://prefabs"}) {
        for (std::string& Path : Vfs.ListFiles(Folder, core::PrefabFileSuffix, true)) {
            Paths.emplace_back(core::PathText{Path});
        }
    }
    return Paths;
}

EntityRef Commands::SpawnPrefab(const core::PrefabPath& Prefab, PrefabSpawnOptions Options) {
    const core::Uuid RootUuid = Owner->TakeSeededUuid();
    PendingPrefabSpawns.push_back(
        PendingPrefabSpawn{.Prefab = Prefab, .RootUuid = RootUuid, .Options = std::move(Options)}
    );
    return EntityRef{.Id = RootUuid, .Entity = EntityId{}};
}

const PrefabSpawnOptions* Commands::FindPendingSpawn(const EntityRef& Root) const noexcept {
    const auto Found = std::ranges::find(PendingPrefabSpawns, Root.Id, &PendingPrefabSpawn::RootUuid);
    return Found != PendingPrefabSpawns.end() ? &Found->Options : nullptr;
}
}  // namespace plana::world
