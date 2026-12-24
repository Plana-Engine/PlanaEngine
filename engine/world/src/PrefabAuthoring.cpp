#include "plana/world/PrefabAuthoring.h"

#include <algorithm>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ChangedFields.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/EntityLinks.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

void RemapEntityLinks(
    core::Json& Value,
    const World& Source,
    const std::map<std::string, std::string, std::less<>>& Renamed,
    std::string& OutOutside
) {
    if (Value.IsArray()) {
        for (core::Json& Child : Value.Elements()) {
            RemapEntityLinks(Child, Source, Renamed, OutOutside);
        }
        return;
    }
    if (Value.IsObject()) {
        for (const auto& [Key, Unused] : Value.Members()) {
            if (core::Json* const Child = Value.Find(Key)) {
                RemapEntityLinks(*Child, Source, Renamed, OutOutside);
            }
        }
        return;
    }
    const std::string* const Text = Value.AsString();
    const std::optional<core::Uuid> Id = Text != nullptr ? core::Uuid::Parse(*Text) : std::nullopt;
    if (!Id.has_value() || !Id->IsValid()) {
        return;
    }
    if (const auto Found = Renamed.find(*Text); Found != Renamed.end()) {
        Value = Found->second;
    } else if (OutOutside.empty() && Source.FindEntityByUuid(*Id).IsValid()) {
        OutOutside = *Text;
    }
}

std::set<core::Uuid> CollectInstanceEntities(const World& Source) {
    std::set<core::Uuid> Out;
    Source.Each<PrefabComponent>([&](EntityId Root, const PrefabComponent&) {
        Out.insert(Source.GetUuid(Root));
        for (const core::Uuid& Member : ListPrefabInstanceMembers(Source, Root)) {
            Out.insert(Member);
        }
    });
    return Out;
}

void RenameStrings(core::Json& Value, const std::map<std::string, std::string, std::less<>>& Renamed) {
    if (Value.IsArray()) {
        for (core::Json& Child : Value.Elements()) {
            RenameStrings(Child, Renamed);
        }
        return;
    }
    if (Value.IsObject()) {
        for (const auto& [Key, Unused] : Value.Members()) {
            if (core::Json* const Child = Value.Find(Key)) {
                RenameStrings(*Child, Renamed);
            }
        }
        return;
    }
    const std::string* const Text = Value.AsString();
    if (Text == nullptr) {
        return;
    }
    if (const auto Found = Renamed.find(*Text); Found != Renamed.end()) {
        Value = Found->second;
    }
}

struct InstanceEntity {
    core::Uuid RootUuid{};
    std::shared_ptr<const PrefabTemplate> Template;
    core::Uuid LocalUuid{};
    bool IsRoot = false;
};

using InstanceIndex = std::map<core::Uuid, InstanceEntity>;
using MemberUuidTexts = std::set<std::string, std::less<>>;

[[nodiscard]] MemberUuidTexts ListMemberUuidTexts(const InstanceEntity& Root) {
    MemberUuidTexts Members;
    for (const PrefabEntity& Entity : Root.Template->Entities | std::views::drop(1)) {
        Members.insert(MakePrefabInstanceUuid(Root.RootUuid, *Root.Template, Entity.LocalUuid).ToString());
    }
    return Members;
}

void SplitRootFields(
    const World& Source,
    const MemberUuidTexts& Members,
    const std::string& Component,
    const core::Json& Fields,
    core::Json& OutStay,
    core::Json& OutToPrefab
) {
    if (IsPrefabInstanceRootComponent(Component)) {
        OutStay[Component] = Fields;
        return;
    }
    if (Fields.IsEmpty()) {
        OutToPrefab[Component] = core::Json::MakeObject();
    }
    for (const auto& [FieldKey, Value] : Fields.Members()) {
        const std::string* const Target = Value.AsString();
        const bool LinksOut =
            IsReferenceField(Source, Component, FieldKey) && (Target == nullptr || !Members.contains(*Target));
        (LinksOut ? OutStay : OutToPrefab)[Component][FieldKey] = Value;
    }
}

void SplitRootEdits(
    const World& Source,
    const InstanceEntity& Root,
    const SceneEditSet::EntityEdits& Recorded,
    SceneEditSet::EntityEdits& OutStay,
    SceneEditSet::EntityEdits& OutToPrefab
) {
    const MemberUuidTexts Members = ListMemberUuidTexts(Root);
    OutStay.Spawned = Recorded.Spawned;
    OutStay.ReplacesFileEntry = Recorded.ReplacesFileEntry;
    OutStay.Header = Recorded.Header;
    for (const std::string& Component : Recorded.RemovedComponents) {
        (IsPrefabInstanceRootComponent(Component) ? OutStay : OutToPrefab).RemovedComponents.insert(Component);
    }
    if (Recorded.Spawned) {
        if (const core::Json* const Components = Recorded.Header.Find("components")) {
            core::Json Kept = core::Json::MakeObject();
            core::Json ToPrefab = core::Json::MakeObject();
            for (const auto& [Component, Fields] : Components->Members()) {
                SplitRootFields(Source, Members, Component, Fields, Kept, ToPrefab);
            }
            for (const auto& [Component, Fields] : ToPrefab.Members()) {
                OutToPrefab.ChangedFields.emplace(Component, Fields);
            }
            OutStay.Header["components"] = std::move(Kept);
        }
        return;
    }
    core::Json Stay = core::Json::MakeObject();
    core::Json ToPrefab = core::Json::MakeObject();
    for (const auto& [Component, Fields] : Recorded.ChangedFields) {
        SplitRootFields(Source, Members, Component, Fields, Stay, ToPrefab);
    }
    for (const auto& [Component, Fields] : Stay.Members()) {
        OutStay.ChangedFields.emplace(Component, Fields);
    }
    for (const auto& [Component, Fields] : ToPrefab.Members()) {
        OutToPrefab.ChangedFields.emplace(Component, Fields);
    }
}

void EraseDescendants(core::Json& File, std::set<std::string, std::less<>> Removed) {
    core::Json* const Entries = File.IsObject() ? &File["entities"] : nullptr;
    if (Entries == nullptr || !Entries->IsArray() || Removed.empty()) {
        return;
    }
    bool Changed = true;
    while (Changed) {
        Changed = false;
        for (usize Index = 0; Index < Entries->Size(); ++Index) {
            const core::Json& Entry = *Entries->Element(Index);
            const core::Json* const Components = Entry.Find("components");
            const core::Json* const ChildOf = Components != nullptr ? Components->Find("ChildOf") : nullptr;
            const std::string Parent = ChildOf != nullptr ? ChildOf->StringOr("parent") : std::string{};
            if (!Parent.empty() && Removed.contains(Parent)) {
                Removed.insert(Entry.StringOr("uuid"));
                Entries->EraseElement(Index);
                Changed = true;
                break;
            }
        }
    }
}

void IndexInstance(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    const core::Uuid& RootUuid,
    const core::PrefabPath& Prefab,
    InstanceIndex& OutIndex
) {
    std::shared_ptr<const PrefabTemplate> Template = ComponentSource.GetPrefabs().Find(Prefab);
    if (Template == nullptr) {
        core::Result<PrefabTemplate> Read = ReadPrefabFile(ComponentSource, Vfs, Prefab);
        if (!Read) {
            return;
        }
        Template = std::make_shared<const PrefabTemplate>(*std::move(Read));
    }
    bool IsRoot = true;
    for (const PrefabEntity& Entity : Template->Entities) {
        OutIndex[MakePrefabInstanceUuid(RootUuid, *Template, Entity.LocalUuid)] = InstanceEntity{
            .RootUuid = RootUuid,
            .Template = Template,
            .LocalUuid = Entity.LocalUuid,
            .IsRoot = IsRoot,
        };
        IsRoot = false;
    }
}

[[nodiscard]] InstanceIndex IndexLiveInstances(const World& Source, const platform::VirtualFileSystem& Vfs) {
    InstanceIndex Index;
    Source.Each<PrefabComponent>([&](EntityId Root, const PrefabComponent& Prefab) {
        IndexInstance(Source, Vfs, Source.GetUuid(Root), Prefab.Path, Index);
    });
    return Index;
}

[[nodiscard]] InstanceIndex IndexSceneInstances(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    const core::Json& Scene
) {
    InstanceIndex Index;
    const core::Json* const Entries = Scene.Find("entities");
    if (Entries == nullptr) {
        return Index;
    }
    for (const core::Json& Entry : Entries->Elements()) {
        const core::Json* const Components = Entry.Find("components");
        const core::Json* const Prefab = Components != nullptr ? Components->Find("Prefab") : nullptr;
        const std::optional<core::Uuid> Id = core::Uuid::Parse(Entry.StringOr("uuid"));
        if (Prefab != nullptr && Id.has_value()) {
            IndexInstance(ComponentSource, Vfs, *Id, core::PrefabPath(Prefab->StringOr("path")), Index);
        }
    }
    return Index;
}

// The one place that decides which edits belong to a prefab file: these leave InOutEdits, the scene's own stay.
[[nodiscard]] SceneEditSet TakeEditsOfPrefabs(
    const World& ComponentSource,
    const InstanceIndex& Instances,
    SceneEditSet& InOutEdits
) {
    SceneEditSet Taken;
    SceneEditSet Remaining = InOutEdits;
    for (const auto& [Id, Recorded] : InOutEdits.GetEntityEdits()) {
        const auto Where = Instances.find(Id);
        if (Where == Instances.end() || (Recorded.Spawned && !Where->second.IsRoot)) {
            continue;
        }
        SceneEditSet::EntityEdits Stay;
        SceneEditSet::EntityEdits ToPrefab;
        if (Where->second.IsRoot) {
            SplitRootEdits(ComponentSource, Where->second, Recorded, Stay, ToPrefab);
        } else {
            ToPrefab = Recorded;
        }
        if (!ToPrefab.IsEmpty()) {
            Taken.SetEntityEdits(Id, std::move(ToPrefab));
            Remaining.SetEntityEdits(Id, std::move(Stay));
        }
    }
    InOutEdits = std::move(Remaining);
    return Taken;
}

}  // namespace

core::Uuid MakePrefabLocalUuid(const core::Uuid& EntityUuid) {
    return core::Uuid::FromName(std::format("prefab-local:{}", EntityUuid.ToString()));
}

core::Result<core::Json> BuildPrefabFromEntities(const World& Source, EntityId Root) {
    if (!Source.IsAlive(Root)) {
        return core::Fail(core::ErrorCode::NotFound, "the entity to save as a prefab does not exist");
    }
    const std::vector<EntityId> Entities = Source.CollectWithDescendants(Root);
    const std::set<core::Uuid> InInstances = CollectInstanceEntities(Source);
    std::map<std::string, std::string, std::less<>> Renamed;
    for (const EntityId Entity : Entities) {
        const core::Uuid Id = Source.GetUuid(Entity);
        if (InInstances.contains(Id)) {
            return core::Fail(
                core::ErrorCode::Unsupported,
                std::format(
                    "entity {} belongs to a prefab instance; prefabs cannot hold other prefabs yet",
                    Id.ToString()
                )
            );
        }
        Renamed.emplace(Id.ToString(), MakePrefabLocalUuid(Id).ToString());
    }

    core::Json Entries = core::Json::MakeArray();
    for (const EntityId Entity : Entities) {
        const core::Json Full = Source.SerializeEntity(Entity, core::FieldFilter::Saved);
        const core::Json* const Components = Full.Find("components");
        core::Json Kept = Components != nullptr ? SceneSerializer::SceneComponentsOf(Source, Entity, *Components)
                                                : core::Json::MakeObject();
        if (Entity == Root) {
            Kept.Erase("ChildOf");
            if (Kept.Contains("Transform")) {
                Kept["Transform"] = core::Json::MakeObject();
            }
        }
        std::string Outside;
        RemapEntityLinks(Kept, Source, Renamed, Outside);
        if (!Outside.empty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "entity {} refers to entity {} outside the selection; a prefab can only link inside itself",
                    Source.GetUuid(Entity).ToString(),
                    Outside
                )
            );
        }
        Entries.PushBack(
            core::Json{
                {"uuid", Renamed.at(Source.GetUuid(Entity).ToString())},
                {"name", Full.StringOr("name")},
                {"components", std::move(Kept)},
            }
        );
    }

    core::Json Prefab{
        {"schema_version", SceneSerializer::CurrentSchemaVersion},
        {"entities", std::move(Entries)},
    };
    if (!Source.GetRequiredGameModule().empty()) {
        Prefab["required_game_module"] = Source.GetRequiredGameModule();
    }
    return Prefab;
}

std::vector<EntityFields> FindMovedLinks(const World& Source, const std::map<core::Uuid, core::Uuid>& Moved) {
    std::vector<EntityFields> Linking;
    for (const EntityId Entity : Source.GetAliveEntitiesSorted()) {
        if (Moved.contains(Source.GetUuid(Entity))) {
            continue;
        }
        const core::Json Whole = Source.SerializeEntity(Entity, core::FieldFilter::Editable);
        const core::Json* const Before = Whole.Find("components");
        if (Before == nullptr) {
            continue;
        }
        core::Json After = *Before;
        ForEachEntityLink(Source, After, [&Moved](std::string_view, std::string_view, core::Json& Slot) {
            const std::string* const Text = Slot.AsString();
            const std::optional<core::Uuid> Id = Text != nullptr ? core::Uuid::Parse(*Text) : std::nullopt;
            if (const auto Found = Id.has_value() ? Moved.find(*Id) : Moved.end(); Found != Moved.end()) {
                Slot = Found->second.ToString();
            }
        });
        core::Json Changed = core::Json::MakeObject();
        for (const auto& [Component, Fields] : After.Members()) {
            core::Json ChangedFields = FindChangedFields(Source, Component, (*Before)[Component], Fields);
            if (!ChangedFields.IsEmpty()) {
                Changed[Component] = std::move(ChangedFields);
            }
        }
        if (!Changed.IsEmpty()) {
            Linking.push_back({.Entity = Entity, .Components = std::move(Changed)});
        }
    }
    return Linking;
}

std::optional<PrefabInstanceInfo> FindPrefabInstanceOf(const World& Source, EntityId Entity) {
    EntityId Root = Entity;
    for (u32 Depth = 0; Source.IsAlive(Root) && !Source.Has<PrefabComponent>(Root); ++Depth) {
        const auto* const ChildOf = Source.TryGet<ChildOfComponent>(Root);
        if (ChildOf == nullptr || Depth == World::MaxTransformParentDepth) {
            return std::nullopt;
        }
        Root = Source.Resolve(ChildOf->Parent);
    }
    if (!Source.IsAlive(Root)) {
        return std::nullopt;
    }
    const bool IsMember = std::ranges::any_of(
        ListPrefabInstanceMembers(Source, Root),
        [EntityUuid = Source.GetUuid(Entity)](const core::Uuid& Member) {
            return Member == EntityUuid;
        }
    );
    if (Root != Entity && !IsMember) {
        return std::nullopt;
    }
    PrefabInstanceInfo Info{.Root = Root, .Prefab = Source.Get<PrefabComponent>(Root).Path};
    Source.Each<PrefabComponent>([&](EntityId, const PrefabComponent& Other) {
        Info.LiveInstanceCount += Other.Path == Info.Prefab ? 1u : 0u;
    });
    return Info;
}

bool IsPrefabInstanceMember(const World& Source, EntityId Entity) {
    const std::optional<PrefabInstanceInfo> Instance = FindPrefabInstanceOf(Source, Entity);
    return Instance.has_value() && Instance->Root != Entity;
}

core::Result<std::vector<EntityId>> DuplicateEntity(World& Target, EntityId Root) {
    if (IsPrefabInstanceMember(Target, Root)) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "this entity is a part of a prefab instance; duplicate the instance's root, or add the part to the prefab"
        );
    }
    const std::vector<EntityId> Originals = Target.CollectWithDescendants(Root);
    std::map<std::string, std::string, std::less<>> Renamed;
    for (const EntityId Original : Originals) {
        const core::Uuid Id = Target.GetUuid(Original);
        const core::Uuid CopyId = core::Uuid::NewRandom();
        const bool Added = Renamed.try_emplace(Id.ToString(), CopyId.ToString()).second;
        const auto* const Prefab = std::as_const(Target).TryGet<PrefabComponent>(Original);
        const std::shared_ptr<const PrefabTemplate> Template =
            Added && Prefab != nullptr ? Target.GetPrefabs().Find(Prefab->Path) : nullptr;
        if (Template == nullptr) {
            continue;
        }
        for (const PrefabEntity& Entity : Template->Entities | std::views::drop(1)) {
            Renamed.emplace(
                MakePrefabInstanceUuid(Id, *Template, Entity.LocalUuid).ToString(),
                MakePrefabInstanceUuid(CopyId, *Template, Entity.LocalUuid).ToString()
            );
        }
    }

    std::vector<EntityId> Copies;
    for (const EntityId Original : Originals) {
        const core::Json Whole = Target.SerializeEntity(Original, core::FieldFilter::Saved);
        const core::Json* const Found = Whole.Find("components");
        core::Json Components = Found != nullptr ? *Found : core::Json::MakeObject();
        SceneSerializer::ClearRuntimeLinks(Target, Components);
        RenameStrings(Components, Renamed);
        const std::string& CopyText = Renamed.at(Target.GetUuid(Original).ToString());
        const std::optional<core::Uuid> CopyId = core::Uuid::Parse(CopyText);
        if (!CopyId.has_value()) {
            return core::Fail(core::ErrorCode::Internal, std::format("'{}' is not a uuid", CopyText));
        }
        Copies.push_back(Target.SpawnWithUuid(Whole.StringOr("name"), *CopyId));
        if (core::Result<void> Applied =
                Target.ApplyEntityComponentsJson(Copies.back(), Components, core::FieldFilter::Saved);
            !Applied) {
            for (const EntityId Copy : std::views::reverse(Copies)) {
                Target.Despawn(Copy);
            }
            return core::Fail(std::move(Applied).error());
        }
    }
    Target.SyncTransforms();
    return Copies;
}

core::Result<std::vector<PrefabPatchBack>> TakePrefabPatchBacks(
    const World& Source,
    const platform::VirtualFileSystem& Vfs,
    SceneEditSet& Edits
) {
    const InstanceIndex Instances = IndexLiveInstances(Source, Vfs);
    std::map<std::string, usize, std::less<>> InstanceCounts;
    for (const auto& [Id, Where] : Instances) {
        InstanceCounts[Where.Template->Path.GetPath()] += Where.IsRoot ? 1u : 0u;
    }
    std::map<std::string, std::map<core::Uuid, SceneEditSet>, std::less<>> ByFile;
    std::map<core::Uuid, std::shared_ptr<const PrefabTemplate>> TemplateOfRoot;
    SceneEditSet Remaining = Edits;
    const SceneEditSet ToPrefabs = TakeEditsOfPrefabs(Source, Instances, Remaining);
    for (const auto& [Id, ToPrefab] : ToPrefabs.GetEntityEdits()) {
        const InstanceEntity& Where = Instances.at(Id);
        ByFile[Where.Template->Path.GetPath()][Where.RootUuid].SetEntityEdits(Where.LocalUuid, ToPrefab);
        TemplateOfRoot[Where.RootUuid] = Where.Template;
    }

    std::vector<PrefabPatchBack> Patches;
    for (const auto& [Path, ByInstance] : ByFile) {
        core::Result<core::Json> ParsedFile = Vfs.ReadJson(Path);
        if (!ParsedFile) {
            return core::Fail(std::move(ParsedFile).error().WithContext("prefab instance edits cannot be saved"));
        }
        if (!ParsedFile->IsObject()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("prefab instance edits cannot be saved: '{}' is not a JSON object", Path)
            );
        }
        core::Json& File = *ParsedFile;
        if (core::Result<void> Resolved = SceneSerializer::ResolveFileNames(Source, File); !Resolved) {
            return core::Fail(std::move(Resolved).error().WithContext(Path));
        }
        for (const auto& [RootUuid, InstanceEdits] : ByInstance) {
            if (const std::vector<core::Uuid> Missing = InstanceEdits.ApplyTo(File); !Missing.empty()) {
                return core::Fail(
                    core::ErrorCode::NotFound,
                    std::format(
                        "prefab file '{}' no longer has entity {} edited in instance {}; reload the scene, then edit "
                        "again",
                        Path,
                        Missing.front().ToString(),
                        RootUuid.ToString()
                    )
                );
            }
            const PrefabTemplate& Template = *TemplateOfRoot.at(RootUuid);
            std::map<std::string, std::string, std::less<>> ToLocal;
            for (const PrefabEntity& Entity : Template.Entities) {
                ToLocal.emplace(
                    MakePrefabInstanceUuid(RootUuid, Template, Entity.LocalUuid).ToString(),
                    Entity.LocalUuid.ToString()
                );
            }
            RenameStrings(File, ToLocal);
            std::set<std::string, std::less<>> Deleted;
            for (const auto& [LocalUuid, Recorded] : InstanceEdits.GetEntityEdits()) {
                if (Recorded.Destroyed) {
                    Deleted.insert(LocalUuid.ToString());
                }
            }
            EraseDescendants(File, std::move(Deleted));
        }
        if (const core::Result<PrefabTemplate> Checked = ReadPrefabJson(Source, core::PrefabPath(Path), File);
            !Checked) {
            return core::Fail(
                Checked.error().WithContext(std::format("instance edits cannot be saved into prefab '{}'", Path))
            );
        }
        Patches.push_back(
            PrefabPatchBack{
                .Prefab = core::PrefabPath(Path),
                .NewFile = std::move(File),
                .InstanceCount = InstanceCounts[Path],
            }
        );
    }
    Edits = std::move(Remaining);
    return Patches;
}

SceneEditSet TakeInstanceEdits(const World& Source, const platform::VirtualFileSystem& Vfs, SceneEditSet& Edits) {
    return TakeEditsOfPrefabs(Source, IndexLiveInstances(Source, Vfs), Edits);
}

core::Result<void> ApplyInstanceEdits(World& Target, const SceneEditSet& InstanceEdits) {
    for (const auto& [Id, Edits] : InstanceEdits.GetEntityEdits()) {
        if (Edits.Destroyed) {
            continue;
        }
        const EntityId Entity = Target.FindEntityByUuid(Id);
        if (!Entity.IsValid()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("instance entity {} is not in the scene", Id.ToString())
            );
        }
        if (Edits.Header.Contains("name")) {
            Target.AddOrReplace<NameComponent>(Entity).Name = Edits.Header.StringOr("name");
        }
        core::Json Components = core::Json::MakeObject();
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            Components[Component] = Fields;
        }
        if (core::Result<void> Applied = Target.ApplyEntityComponentsJson(Entity, Components, core::FieldFilter::Saved);
            !Applied) {
            return core::Fail(Applied.error().WithContext(std::format("instance entity {}", Id.ToString())));
        }
        const std::vector<std::string> Removed(Edits.RemovedComponents.begin(), Edits.RemovedComponents.end());
        if (core::Result<void> Gone = Target.RemoveEntityComponentsByName(Entity, Removed); !Gone) {
            return core::Fail(Gone.error().WithContext(std::format("instance entity {}", Id.ToString())));
        }
    }
    for (const auto& [Id, Edits] : InstanceEdits.GetEntityEdits()) {
        const EntityId Entity = Edits.Destroyed ? Target.FindEntityByUuid(Id) : EntityId{};
        if (Entity.IsValid()) {
            Target.Despawn(Entity);
        }
    }
    return {};
}

EditedScene PutEditsIntoScene(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    core::Json Scene,
    SceneEditSet Edits
) {
    // The edits themselves add instances and change prefab paths, so only the edited scene names every instance.
    core::Json WithAllEdits = Scene;
    std::vector<core::Uuid> Skipped = Edits.ApplyTo(WithAllEdits);
    SceneEditSet InstanceEdits =
        TakeEditsOfPrefabs(ComponentSource, IndexSceneInstances(ComponentSource, Vfs, WithAllEdits), Edits);
    Skipped = Edits.ApplyTo(Scene);
    return EditedScene{
        .Scene = std::move(Scene),
        .InstanceEdits = std::move(InstanceEdits),
        .Skipped = std::move(Skipped),
    };
}

}  // namespace plana::world
