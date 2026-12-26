#include "plana/world/PrefabAuthoring.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ChangedFields.h"
#include "PrefabVariant.h"
#include "plana/core/PathText.h"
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
    core::Uuid& OutOutside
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
    } else if (!OutOutside.IsValid() && Source.FindEntityByUuid(*Id).IsValid()) {
        OutOutside = *Id;
    }
}

// The name a person sees, or the uuid of an entity without one.
[[nodiscard]] std::string LabelOf(const World& Source, const core::Uuid& Id) {
    const auto* const Name = Source.TryGet<NameComponent>(Source.FindEntityByUuid(Id));
    return std::format("'{}'", Name != nullptr && !Name->Name.empty() ? Name->Name : Id.ToString());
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

// What the instances of one prefab file change in it, by the uuids of the file.
struct PrefabFileEdits {
    SceneEditSet Edits;
    usize OverruledCount = 0;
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
    OutStay.Kind = Recorded.Kind;
    OutStay.ReplacesFileEntry = Recorded.ReplacesFileEntry;
    OutStay.SpawnedEntry = Recorded.SpawnedEntry;
    OutStay.Name = Recorded.Name;
    OutStay.RecordedAt = Recorded.RecordedAt;
    OutToPrefab.RecordedAt = Recorded.RecordedAt;
    for (const std::string& Component : Recorded.RemovedComponents) {
        (IsPrefabInstanceRootComponent(Component) ? OutStay : OutToPrefab).RemovedComponents.insert(Component);
    }
    if (Recorded.Kind == EntityEditKind::Spawned) {
        if (const core::Json* const Components = Recorded.SpawnedEntry.Find("components")) {
            core::Json Kept = core::Json::MakeObject();
            core::Json ToPrefab = core::Json::MakeObject();
            for (const auto& [Component, Fields] : Components->Members()) {
                SplitRootFields(Source, Members, Component, Fields, Kept, ToPrefab);
            }
            for (const auto& [Component, Fields] : ToPrefab.Members()) {
                OutToPrefab.ChangedFields.emplace(Component, Fields);
            }
            OutStay.SpawnedEntry["components"] = std::move(Kept);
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
            IndexInstance(ComponentSource, Vfs, *Id, core::PrefabPath(core::PathText{Prefab->StringOr("path")}), Index);
        }
    }
    return Index;
}

// A part put back under an instance after the prefab lost it is one of the instance's again.
void IndexPartsPutBack(const SceneEditSet& Edits, InstanceIndex& InOutIndex) {
    bool Found = true;
    while (Found) {
        Found = false;
        for (const auto& [Id, Recorded] : Edits.GetEntityEdits()) {
            if (!Recorded.PrefabLocalUuid.IsValid() || InOutIndex.contains(Id)) {
                continue;
            }
            const auto Above = InOutIndex.find(ReadParentUuid(Recorded.SpawnedEntry));
            if (Above == InOutIndex.end()) {
                continue;
            }
            InstanceEntity Part = Above->second;
            Part.LocalUuid = Recorded.PrefabLocalUuid;
            Part.IsRoot = false;
            if (MakePrefabInstanceUuid(Part.RootUuid, *Part.Template, Part.LocalUuid) == Id) {
                InOutIndex.emplace(Id, std::move(Part));
                Found = true;
            }
        }
    }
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
        if (Where == Instances.end() ||
            (Recorded.Kind == EntityEditKind::Spawned && !Where->second.IsRoot &&
             !Recorded.PrefabLocalUuid.IsValid())) {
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
                    "{} belongs to a prefab instance, and a prefab cannot hold another one yet: unpack the instance "
                    "first (prefab_unpack)",
                    LabelOf(Source, Id)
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
            // A new instance has the size and direction this one was given; each stands where it is put.
            if (core::Json* const Transform = Kept.Find("Transform")) {
                Transform->Erase("position");
            }
        }
        core::Uuid Outside;
        RemapEntityLinks(Kept, Source, Renamed, Outside);
        if (Outside.IsValid()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{} refers to {} outside the selection; a prefab can only link inside itself",
                    LabelOf(Source, Source.GetUuid(Entity)),
                    LabelOf(Source, Outside)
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
    SceneSerializer::DropDefaultFields(Source, Prefab);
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
    PrefabInstanceInfo Info{.Root = Root, .Prefab = Source.Get<PrefabComponent>(Root).Path};
    if (const std::shared_ptr<const PrefabTemplate> Template = Source.GetPrefabs().Find(Info.Prefab)) {
        const auto Part = std::ranges::find_if(Template->Entities, [&](const PrefabEntity& Candidate) {
            return MakePrefabInstanceUuid(Source.GetUuid(Root), *Template, Candidate.LocalUuid) ==
                Source.GetUuid(Entity);
        });
        Info.LocalUuid = Part != Template->Entities.end() ? Part->LocalUuid : core::Uuid{};
    }
    if (Root != Entity && !Info.LocalUuid.IsValid()) {
        return std::nullopt;
    }
    Source.Each<PrefabComponent>([&](EntityId, const PrefabComponent& Other) {
        Info.LiveInstanceCount += Other.Path == Info.Prefab ? 1u : 0u;
    });
    return Info;
}

void RecordDestroyedWith(SceneEditSet& Edits, const World& Source, EntityId Entity, std::span<const EntityId> Removed) {
    const std::optional<PrefabInstanceInfo> Instance = FindPrefabInstanceOf(Source, Entity);
    if (Instance.has_value() && Instance->Root != Entity && std::ranges::contains(Removed, Instance->Root)) {
        Edits.DiscardEntityEdits(Source.GetUuid(Entity));
    } else {
        Edits.RecordDestroyed(Source, Entity);
    }
}

bool IsPrefabInstanceMember(const World& Source, EntityId Entity) {
    const std::optional<PrefabInstanceInfo> Instance = FindPrefabInstanceOf(Source, Entity);
    return Instance.has_value() && Instance->Root != Entity;
}

core::Result<void> CheckPartStaysInInstance(
    const World& Source,
    EntityId Part,
    const core::Json& Components,
    std::span<const std::string> RemovedComponents
) {
    const std::optional<PrefabInstanceInfo> Instance =
        Source.IsAlive(Part) && !Source.IsSpawnedAtRuntime(Part) ? FindPrefabInstanceOf(Source, Part) : std::nullopt;
    if (!Instance.has_value() || Instance->Root == Part) {
        return {};
    }
    const auto IsInside = [&](const core::Uuid& Id) {
        const std::optional<PrefabInstanceInfo> Other = FindPrefabInstanceOf(Source, Source.FindEntityByUuid(Id));
        return Other.has_value() && Other->Root == Instance->Root;
    };
    std::string Problem;
    if (std::ranges::contains(RemovedComponents, "ChildOf")) {
        Problem = "it needs a parent inside the instance";
    }
    if (Components.IsObject()) {
        ForEachEntityLink(
            Source,
            Components,
            [&](std::string_view Component, std::string_view Field, const core::Json& Slot) {
                const std::string* const Text = Slot.AsString();
                const core::Uuid Linked =
                    Text != nullptr ? core::Uuid::Parse(*Text).value_or(core::Uuid{}) : core::Uuid{};
                if (!Linked.IsValid() && Component == "ChildOf") {
                    Problem = "it needs a parent inside the instance";
                } else if (Linked.IsValid() && !IsInside(Linked)) {
                    Problem = std::format("its {}.{} can only name an entity of the same instance", Component, Field);
                }
            }
        );
    }
    if (Problem.empty()) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Refused,
        std::format(
            "{} is a part of an instance of '{}', which every instance shares: {}",
            LabelOf(Source, Source.GetUuid(Part)),
            Instance->Prefab.GetPath(),
            Problem
        )
    );
}

core::Result<void> CheckPartsCanGo(const World& Source, std::span<const EntityId> Removed) {
    for (const EntityId Part : Removed) {
        const std::optional<PrefabInstanceInfo> Instance = FindPrefabInstanceOf(Source, Part);
        if (!Instance.has_value() || std::ranges::contains(Removed, Instance->Root)) {
            continue;
        }
        const std::string PartText = Source.GetUuid(Part).ToString();
        std::vector<core::Uuid> Members = ListPrefabInstanceMembers(Source, Instance->Root);
        Members.push_back(Source.GetUuid(Instance->Root));
        for (const core::Uuid& Id : Members) {
            const EntityId Member = Source.FindEntityByUuid(Id);
            if (!Source.IsAlive(Member) || std::ranges::contains(Removed, Member)) {
                continue;
            }
            const core::Json Whole = Source.SerializeEntity(Member, core::FieldFilter::Saved);
            std::string Link;
            ForEachEntityLink(
                Source,
                Whole["components"],
                [&](std::string_view Component, std::string_view Field, const core::Json& Slot) {
                    if (const std::string* const Text = Slot.AsString(); Text != nullptr && *Text == PartText) {
                        Link = std::format("{}.{}", Component, Field);
                    }
                }
            );
            if (!Link.empty()) {
                return core::Fail(
                    core::ErrorCode::Refused,
                    std::format(
                        "{} is a part of an instance of '{}', and {} of its part '{}' still names it; clear "
                        "that first",
                        LabelOf(Source, Source.GetUuid(Part)),
                        Instance->Prefab.GetPath(),
                        Link,
                        Whole.StringOr("name")
                    )
                );
            }
        }
    }
    return {};
}

core::Result<core::Json> CopyEntities(const World& Source, std::span<const EntityId> Roots) {
    std::unordered_set<u64> Listed;
    core::Json Entities = core::Json::MakeArray();
    for (const EntityId Root : Roots) {
        if (IsPrefabInstanceMember(Source, Root)) {
            return core::Fail(
                core::ErrorCode::Unsupported,
                "this entity is a part of a prefab instance; duplicate the instance's root, or add the part to the "
                "prefab"
            );
        }
        for (const EntityId Original : Source.CollectWithDescendants(Root)) {
            if (!Listed.insert(Original.Pack64()).second) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    "an entity to duplicate is under another one of them, which copies it already"
                );
            }
            core::Json Whole = Source.SerializeEntity(Original, core::FieldFilter::Saved);
            const core::Json* const Components = Whole.Find("components");
            Entities.PushBack(
                core::Json{
                    {"uuid", Source.GetUuid(Original).ToString()},
                    {"name", Whole.StringOr("name")},
                    {"root", Original == Root},
                    {"components", Components != nullptr ? *Components : core::Json::MakeObject()},
                }
            );
        }
    }
    return core::Json{{"entities", std::move(Entities)}};
}

core::Result<EntityCopies> PasteEntities(World& Target, const core::Json& Copied, EntityId ParentOfOrphans) {
    std::map<std::string, std::string, std::less<>> Renamed;
    std::set<core::Uuid> Listed;
    for (const core::Json& Entity : Copied["entities"].Elements()) {
        const std::string Text = Entity.StringOr("uuid");
        const std::optional<core::Uuid> Id = core::Uuid::Parse(Text);
        if (!Id.has_value() || !Entity["components"].IsObject()) {
            return core::Fail(core::ErrorCode::InvalidData, "a copied entity has no uuid or no components");
        }
        if (!Listed.insert(*Id).second) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("the entity '{}' is copied twice", Text));
        }
        const core::Uuid CopyId = core::Uuid::NewRandom();
        const auto [Place, Added] = Renamed.try_emplace(Id->ToString(), CopyId.ToString());
        // The copy may write its UUIDs in upper case, and its links in the same way.
        const std::string NewText = Place->second;
        Renamed.try_emplace(Text, NewText);
        const std::string Prefab = Entity["components"]["Prefab"].StringOr("path");
        const std::shared_ptr<const PrefabTemplate> Template =
            Added && !Prefab.empty() ? Target.GetPrefabs().Find(core::PrefabPath(core::PathText(Prefab))) : nullptr;
        if (Template == nullptr) {
            continue;
        }
        for (const PrefabEntity& Part : Template->Entities | std::views::drop(1)) {
            Renamed.emplace(
                MakePrefabInstanceUuid(*Id, *Template, Part.LocalUuid).ToString(),
                MakePrefabInstanceUuid(CopyId, *Template, Part.LocalUuid).ToString()
            );
        }
    }
    if (Renamed.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "there are no entities to paste");
    }
    std::unordered_set<std::string> NewUuids;
    for (const auto& [Original, Copy] : Renamed) {
        NewUuids.insert(Copy);
    }

    EntityCopies Copies;
    for (const core::Json& Entity : Copied["entities"].Elements()) {
        core::Json Components = Entity["components"];
        // In this order: a link inside the copy leads to the copy, also when the game spawned the original.
        RenameStrings(Components, Renamed);
        SceneSerializer::ClearRuntimeLinks(Target, Components);
        // Copied from another scene, or deleted since.
        bool ParentIsGone = false;
        ForEachEntityLink(Target, Components, [&](std::string_view Component, std::string_view, core::Json& Slot) {
            const std::string* const Text = Slot.AsString();
            const core::Uuid Linked = Text != nullptr ? core::Uuid::Parse(*Text).value_or(core::Uuid{}) : core::Uuid{};
            if (Linked.IsValid() && !NewUuids.contains(Linked.ToString()) &&
                !Target.IsAlive(Target.FindEntityByUuid(Linked))) {
                Slot = core::Uuid{}.ToString();
                ParentIsGone = ParentIsGone || Component == "ChildOf";
            }
        });
        const bool IsRoot = Entity["root"].AsBool().value_or(false);
        if (ParentIsGone) {
            Components.Erase("ChildOf");
        }
        if (IsRoot && !Components.Contains("ChildOf") && Target.IsAlive(ParentOfOrphans)) {
            Components["ChildOf"] = core::Json{{"parent", Target.GetUuid(ParentOfOrphans).ToString()}};
        }
        const std::string& CopyText = Renamed.at(Entity.StringOr("uuid"));
        const std::optional<core::Uuid> CopyId = core::Uuid::Parse(CopyText);
        if (!CopyId.has_value()) {
            return core::Fail(core::ErrorCode::Internal, std::format("'{}' is not a uuid", CopyText));
        }
        // The parts under a root go by the root's name, so only the root needs one of its own.
        const std::string Name = Entity.StringOr("name");
        Copies.All.push_back(Target.SpawnWithUuid(IsRoot ? Target.MakeUniqueName(Name) : Name, *CopyId));
        if (IsRoot) {
            Copies.Roots.push_back(Copies.All.back());
        }
        if (core::Result<void> Applied =
                Target.ApplyEntityComponentsJson(Copies.All.back(), Components, core::FieldFilter::Saved);
            !Applied) {
            for (const EntityId Copy : std::views::reverse(Copies.All)) {
                Target.Despawn(Copy);
            }
            return core::Fail(std::move(Applied).error());
        }
    }
    Target.SyncTransforms();
    return Copies;
}

core::Result<EntityCopies> DuplicateEntities(World& Target, std::span<const EntityId> Roots) {
    const core::Result<core::Json> Copied = CopyEntities(Target, Roots);
    if (!Copied) {
        return core::Fail(Copied.error());
    }
    return PasteEntities(Target, *Copied, EntityId{});
}

core::Result<std::vector<PrefabFileChange>> TakePrefabFileChanges(
    const World& Source,
    const platform::VirtualFileSystem& Vfs,
    SceneEditSet& Edits
) {
    InstanceIndex Instances = IndexLiveInstances(Source, Vfs);
    IndexPartsPutBack(Edits, Instances);
    std::map<std::string, usize, std::less<>> InstanceCounts;
    for (const auto& [Id, Where] : Instances) {
        InstanceCounts[Where.Template->Path.GetPath()] += Where.IsRoot ? 1u : 0u;
    }
    std::map<std::string, PrefabFileEdits, std::less<>> ByFile;
    SceneEditSet Remaining = Edits;
    const SceneEditSet ToPrefabs = TakeEditsOfPrefabs(Source, Instances, Remaining);
    std::map<core::Uuid, std::map<std::string, std::string, std::less<>>> ToLocalByRoot;
    for (const auto& [Id, Where] : Instances) {
        ToLocalByRoot[Where.RootUuid].emplace(Id.ToString(), Where.LocalUuid.ToString());
    }
    for (const auto& [Id, ToPrefab] : ToPrefabs.GetEntityEdits()) {
        const InstanceEntity& Where = Instances.at(Id);
        SceneEditSet::EntityEdits Local = ToPrefab;
        RenameStrings(Local.SpawnedEntry, ToLocalByRoot.at(Where.RootUuid));
        for (auto& [Component, Fields] : Local.ChangedFields) {
            RenameStrings(Fields, ToLocalByRoot.at(Where.RootUuid));
        }
        PrefabFileEdits& Merged = ByFile[Where.Template->Path.GetPath()];
        if (const SceneEditSet::EntityEdits* const Earlier = Merged.Edits.FindEntityEdits(Where.LocalUuid)) {
            SceneEditSet::EntityEdits Both = *Earlier;
            Merged.OverruledCount += Both.MergeNewer(Local);
            Local = std::move(Both);
        }
        Merged.Edits.SetEntityEdits(Where.LocalUuid, std::move(Local));
    }

    std::vector<PrefabFileChange> Patches;
    for (const auto& [Path, Merged] : ByFile) {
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
        core::Result<core::Json> Whole =
            ReadWholePrefabJson(Source, Vfs, core::PrefabPath(core::PathText{Path}), *ParsedFile);
        if (!Whole) {
            return core::Fail(std::move(Whole).error().WithContext(Path));
        }
        if (const std::vector<core::Uuid> Missing = Merged.Edits.ApplyTo(*Whole); !Missing.empty()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format(
                    "prefab file '{}' no longer has entity {}, which an instance in the scene changed; reload the "
                    "scene, then edit again",
                    Path,
                    Missing.front().ToString()
                )
            );
        }
        std::set<core::Uuid> Deleted;
        for (const auto& [LocalUuid, Recorded] : Merged.Edits.GetEntityEdits()) {
            if (Recorded.Kind == EntityEditKind::Destroyed) {
                Deleted.insert(LocalUuid);
            }
        }
        EraseEntities(*Whole, std::move(Deleted));
        const core::PrefabPath Prefab(core::PathText{Path});
        core::Result<core::Json> File = MakePrefabFileJson(Source, Vfs, Prefab, *std::move(Whole));
        if (!File) {
            return core::Fail(std::move(File).error().WithContext(Path));
        }
        const core::Result<PrefabTemplate> Checked = ReadPrefabJson(Source, Vfs, Prefab, *File);
        const core::Result<void> Fits = Checked
            ? CheckInstancesCanHold(Source, Prefab, Checked->Entities.front().Components)
            : core::Fail(Checked.error());
        if (!Fits) {
            return core::Fail(
                Fits.error().WithContext(std::format("instance edits cannot be saved into prefab '{}'", Path))
            );
        }
        if (core::Result<void> Kept = CheckPrefabVariants(Source, Vfs, Prefab, *File); !Kept) {
            return core::Fail(std::move(Kept).error().WithContext(std::format("prefab '{}'", Path)));
        }
        Patches.push_back(
            PrefabFileChange{
                .Prefab = Prefab,
                .NewFile = *std::move(File),
                .InstanceCount = InstanceCounts[Path],
                .OverruledCount = Merged.OverruledCount,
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
        if (Edits.Kind == EntityEditKind::Destroyed) {
            continue;
        }
        const EntityId Entity = Target.FindEntityByUuid(Id);
        if (!Entity.IsValid()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("instance entity {} is not in the scene", Id.ToString())
            );
        }
        if (const std::optional<std::string> Name = Edits.FindName()) {
            Target.AddOrReplace<NameComponent>(Entity).Name = *Name;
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
        const EntityId Entity = Edits.Kind == EntityEditKind::Destroyed ? Target.FindEntityByUuid(Id) : EntityId{};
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
