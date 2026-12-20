// "Save as prefab": turns a live entity subtree into the content of a new .prefab.json. "Edit the original from any
// instance": moves instance edits into the prefab files they came from.

#include "plana/world/PrefabAuthoring.h"

#include <algorithm>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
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
    core::Uuid Id{};
    if (Text == nullptr || !core::Uuid::TryParse(*Text, Id) || !Id.IsValid()) {
        return;
    }
    if (const auto Found = Renamed.find(*Text); Found != Renamed.end()) {
        Value = Found->second;
    } else if (OutOutside.empty() && Source.FindEntityByUuid(Id).IsValid()) {
        OutOutside = *Text;
    }
}

std::set<core::Uuid> CollectInstanceEntities(const World& Source) {
    std::set<core::Uuid> Out;
    Source.Each<PrefabComponent>([&](EntityId Root, const PrefabComponent& /*Prefab*/) {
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

[[nodiscard]] bool IsInstanceRootComponent(std::string_view Component) {
    return std::ranges::find(PrefabInstanceRootComponents, Component) != PrefabInstanceRootComponents.end();
}

[[nodiscard]] bool HasEdits(const SceneEditSet::EntityEdits& Edits) {
    return Edits.Spawned || Edits.Destroyed || !Edits.Header.IsEmpty() || !Edits.ChangedFields.empty() ||
        !Edits.RemovedComponents.empty();
}

using MemberUuidTexts = std::set<std::string, std::less<>>;

[[nodiscard]] MemberUuidTexts ListMemberUuidTexts(const World& Source, const core::Uuid& RootUuid) {
    MemberUuidTexts Members;
    for (const core::Uuid& Member : ListPrefabInstanceMembers(Source, Source.FindEntityByUuid(RootUuid))) {
        Members.insert(Member.ToString());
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
    if (IsInstanceRootComponent(Component)) {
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
    const core::Uuid& RootUuid,
    const SceneEditSet::EntityEdits& Recorded,
    SceneEditSet::EntityEdits& OutStay,
    SceneEditSet::EntityEdits& OutToPrefab
) {
    const MemberUuidTexts Members = ListMemberUuidTexts(Source, RootUuid);
    OutStay.Spawned = Recorded.Spawned;
    OutStay.Header = Recorded.Header;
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
    for (const std::string& Component : Recorded.RemovedComponents) {
        (IsInstanceRootComponent(Component) ? OutStay : OutToPrefab).RemovedComponents.insert(Component);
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
                (void)Entries->EraseElement(Index);
                Changed = true;
                break;
            }
        }
    }
}

void IndexInstances(
    const World& Source,
    const platform::VirtualFileSystem& Vfs,
    std::map<core::Uuid, InstanceEntity>& OutEntities,
    std::map<std::string, usize, std::less<>>& OutInstanceCounts
) {
    Source.Each<PrefabComponent>([&](EntityId Root, const PrefabComponent& Prefab) {
        std::shared_ptr<const PrefabTemplate> Template = Source.GetPrefabs().Find(Prefab.Path);
        if (Template == nullptr) {
            core::Result<PrefabTemplate> Read = ReadPrefabFile(Source, Vfs, Prefab.Path);
            if (!Read) {
                return;  // Its edits stay in the scene's set; saving the scene reports nothing new for it.
            }
            Template = std::make_shared<const PrefabTemplate>(*std::move(Read));
        }
        ++OutInstanceCounts[Prefab.Path.GetPath()];
        const core::Uuid RootUuid = Source.GetUuid(Root);
        bool IsRoot = true;
        for (const PrefabEntity& Entity : Template->Entities) {
            OutEntities[MakePrefabInstanceUuid(RootUuid, *Template, Entity.LocalUuid)] = InstanceEntity{
                .RootUuid = RootUuid,
                .Template = Template,
                .LocalUuid = Entity.LocalUuid,
                .IsRoot = IsRoot,
            };
            IsRoot = false;
        }
    });
}

}  // namespace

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
        Renamed.emplace(Id.ToString(), core::Uuid::NewRandom().ToString());
    }

    core::Json Entries = core::Json::MakeArray();
    for (const EntityId Entity : Entities) {
        const core::Json Full = Source.SerializeEntity(Entity);
        const core::Json* const Components = Full.Find("components");
        core::Json Kept = Components != nullptr ? SceneSerializer::SceneComponentsOf(Source, Entity, *Components)
                                                : core::Json::MakeObject();
        if (Entity == Root) {
            (void)Kept.Erase("ChildOf");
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

bool FindPrefabInstanceOf(const World& Source, EntityId Entity, PrefabInstanceInfo& OutInfo) {
    if (!Source.IsAlive(Entity)) {
        return false;
    }
    const core::Uuid EntityUuid = Source.GetUuid(Entity);
    EntityId Candidate = Entity;
    for (u32 Depth = 0; Source.IsAlive(Candidate) && Depth <= World::MaxTransformParentDepth; ++Depth) {
        if (const auto* const Prefab = Source.TryGet<PrefabComponent>(Candidate)) {
            const std::vector<core::Uuid> Members = ListPrefabInstanceMembers(Source, Candidate);
            if (Candidate == Entity || std::ranges::any_of(Members, [&EntityUuid](const core::Uuid& Member) {
                    return Member == EntityUuid;
                })) {
                OutInfo = PrefabInstanceInfo{.Root = Candidate, .Prefab = Prefab->Path};
                Source.Each<PrefabComponent>([&](EntityId /*Root*/, const PrefabComponent& Other) {
                    OutInfo.LiveInstanceCount += Other.Path == Prefab->Path ? 1u : 0u;
                });
                return true;
            }
            return false;  // Inside another instance's subtree only through a scene parent link.
        }
        const auto* const ChildOf = Source.TryGet<ChildOfComponent>(Candidate);
        if (ChildOf == nullptr) {
            break;
        }
        Candidate = Source.Resolve(ChildOf->Parent);
    }
    return false;
}

bool IsPrefabInstanceMember(const World& Source, EntityId Entity) {
    PrefabInstanceInfo Instance;
    return FindPrefabInstanceOf(Source, Entity, Instance) && Instance.Root != Entity;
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
        // A part of an instance got its new uuid with the instance's root, which comes before it in the list.
        const auto [Entry, Added] = Renamed.try_emplace(Id.ToString(), core::Uuid::NewRandom().ToString());
        const auto* const Prefab = std::as_const(Target).TryGet<PrefabComponent>(Original);
        const std::shared_ptr<const PrefabTemplate> Template =
            Added && Prefab != nullptr ? Target.GetPrefabs().Find(Prefab->Path) : nullptr;
        if (Template == nullptr) {
            continue;
        }
        core::Uuid CopyId{};
        (void)core::Uuid::TryParse(Entry->second, CopyId);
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
        core::Uuid CopyId{};
        (void)core::Uuid::TryParse(Renamed.at(Target.GetUuid(Original).ToString()), CopyId);
        Copies.push_back(Target.SpawnWithUuid(Whole.StringOr("name"), CopyId));
        if (core::Result<void> Applied =
                Target.ApplyEntityComponentsJson(Copies.back(), Components, core::FieldFilter::Saved);
            !Applied) {
            for (const EntityId Copy : std::views::reverse(Copies)) {
                (void)Target.Despawn(Copy);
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
    std::map<core::Uuid, InstanceEntity> Instances;
    std::map<std::string, usize, std::less<>> InstanceCounts;
    IndexInstances(Source, Vfs, Instances, InstanceCounts);

    std::map<std::string, std::map<core::Uuid, SceneEditSet>, std::less<>> ByFile;
    std::map<core::Uuid, std::shared_ptr<const PrefabTemplate>> TemplateOfRoot;
    SceneEditSet Remaining = Edits;
    for (const auto& [Id, Recorded] : Edits.GetEntityEdits()) {
        const auto Found = Instances.find(Id);
        if (Found == Instances.end()) {
            continue;
        }
        const InstanceEntity& Where = Found->second;
        SceneEditSet::EntityEdits Stay;
        SceneEditSet::EntityEdits ToPrefab;
        if (Where.IsRoot) {
            SplitRootEdits(Source, Where.RootUuid, Recorded, Stay, ToPrefab);
        } else if (Recorded.Spawned) {
            continue;  // A new entity that only shares a uuid with the instance: a scene entity.
        } else {
            ToPrefab = Recorded;
        }
        if (!HasEdits(ToPrefab)) {
            continue;
        }
        ByFile[Where.Template->Path.GetPath()][Where.RootUuid].SetEntityEdits(Where.LocalUuid, std::move(ToPrefab));
        TemplateOfRoot[Where.RootUuid] = Where.Template;
        Remaining.SetEntityEdits(Id, std::move(Stay));
    }

    std::vector<PrefabPatchBack> Patches;
    for (const auto& [Path, ByInstance] : ByFile) {
        const core::Result<std::string> Text = Vfs.ReadText(Path);
        if (!Text) {
            return core::Fail(Text.error().WithContext("prefab instance edits cannot be saved"));
        }
        std::optional<core::Json> ParsedFile = core::Json::Parse(*Text);
        if (!ParsedFile.has_value() || !ParsedFile->IsObject()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("prefab file '{}' is not valid JSON; fix it before saving its instance edits", Path)
            );
        }
        core::Json& File = *ParsedFile;
        if (core::Result<void> Resolved = SceneSerializer::ResolveFileNames(Source, File); !Resolved) {
            return core::Fail(std::move(Resolved).error().WithContext(Path));
        }
        for (const auto& [RootUuid, InstanceEdits] : ByInstance) {
            std::vector<core::Uuid> Missing;
            InstanceEdits.ApplyTo(File, Missing);
            if (!Missing.empty()) {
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

core::Json TakeInstanceEdits(const World& Source, SceneEditSet& Edits) {
    core::Json Taken = core::Json::MakeObject();
    const std::map<core::Uuid, SceneEditSet::EntityEdits> Recorded = Edits.GetEntityEdits();
    for (const auto& [Id, EntityRecorded] : Recorded) {
        const EntityId Entity = Source.FindEntityByUuid(Id);
        PrefabInstanceInfo Info;
        if (EntityRecorded.Spawned || EntityRecorded.Destroyed || !FindPrefabInstanceOf(Source, Entity, Info)) {
            continue;
        }
        SceneEditSet::EntityEdits Stay;
        SceneEditSet::EntityEdits Moved;
        if (Info.Root == Entity) {
            SplitRootEdits(Source, Id, EntityRecorded, Stay, Moved);
        } else {
            Moved = EntityRecorded;
        }
        if (!HasEdits(Moved)) {
            continue;
        }
        core::Json Item{{"components", core::Json::MakeObject()}, {"removed_components", core::Json::MakeArray()}};
        if (const core::Json* const Name = Moved.Header.Find("name")) {
            Item["name"] = *Name;
        }
        for (const auto& [Component, Fields] : Moved.ChangedFields) {
            Item["components"][Component] = Fields;
        }
        for (const std::string& Component : Moved.RemovedComponents) {
            Item["removed_components"].PushBack(Component);
        }
        Taken[Id.ToString()] = std::move(Item);
        Edits.SetEntityEdits(Id, std::move(Stay));
    }
    return Taken;
}

core::Result<void> ApplyInstanceEdits(World& Target, const core::Json& InstanceEdits) {
    for (const auto& [UuidText, Item] : InstanceEdits.Members()) {
        core::Uuid Id{};
        const EntityId Entity = core::Uuid::TryParse(UuidText, Id) ? Target.FindEntityByUuid(Id) : EntityId{};
        if (!Entity.IsValid()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("instance entity {} is not in the scene", UuidText)
            );
        }
        const core::Json* const NameJson = Item.Find("name");
        if (const std::string* const Name = NameJson != nullptr ? NameJson->AsString() : nullptr) {
            Target.AddOrReplace<NameComponent>(Entity).Name = *Name;
        }
        if (const core::Json* const Components = Item.Find("components")) {
            if (core::Result<void> Applied =
                    Target.ApplyEntityComponentsJson(Entity, *Components, core::FieldFilter::Saved);
                !Applied) {
                return core::Fail(Applied.error().WithContext(std::format("instance entity {}", UuidText)));
            }
        }
        std::vector<std::string> Removed;
        if (const core::Json* const RemovedJson = Item.Find("removed_components")) {
            for (const core::Json& Component : RemovedJson->Elements()) {
                if (const std::string* const ComponentName = Component.AsString()) {
                    Removed.push_back(*ComponentName);
                }
            }
        }
        if (core::Result<void> Gone = Target.RemoveEntityComponentsByName(Entity, Removed); !Gone) {
            return core::Fail(Gone.error().WithContext(std::format("instance entity {}", UuidText)));
        }
    }
    return {};
}

}  // namespace plana::world
