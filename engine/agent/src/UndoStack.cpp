#include "plana/agent/UndoStack.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/PathText.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

[[nodiscard]] core::Json ReadComponent(
    const world::World& SourceWorld,
    world::EntityId Entity,
    std::string_view Component
) {
    const world::IComponentPool* Pool = SourceWorld.FindPoolByName(Component);
    return Pool != nullptr ? Pool->SerializeEntityJson(Entity, core::FieldFilter::Editable).value_or(core::Json{})
                           : core::Json{};
}

void KeepFirstValueOfChanged(core::Json& FieldsBefore, const core::Json& Before, const core::Json& Now) {
    for (const auto& [Field, Value] : Before.Members()) {
        if ((!Now.Contains(Field) || Now[Field] != Value) && !FieldsBefore.Contains(Field)) {
            FieldsBefore[Field] = Value;
        }
    }
    for (const auto& [Field, Value] : Now.Members()) {
        if (!Before.Contains(Field) && !FieldsBefore.Contains(Field)) {
            FieldsBefore[Field] = nullptr;
        }
    }
}

[[nodiscard]] core::Json SelectFields(const core::Json& Values, const core::Json& Fields) {
    core::Json Selected = core::Json::MakeObject();
    for (const auto& [Field, Value] : Fields.Members()) {
        Selected[Field] = Values.Contains(Field) ? Values[Field] : core::Json{};
    }
    return Selected;
}

[[nodiscard]] std::string FieldText(const core::Json& Values, std::string_view Field) {
    const core::Json* const Value = Values.Find(Field);
    return Value != nullptr ? core::ToCompactJsonText(*Value) : "-";
}

// What a save would write for the component; nothing for one the scene does not have.
[[nodiscard]] core::Json ReadSceneFields(
    const runtime::Runtime& SourceRuntime,
    const core::Uuid& Id,
    std::string_view Component,
    const world::SceneEditSet::EntityEdits& Edits
) {
    core::Json Fields = core::Json::MakeObject();
    if (Edits.Kind == world::EntityEditKind::Spawned || Edits.RemovedComponents.contains(std::string(Component))) {
        return Fields;
    }
    const world::World* const Saved = SourceRuntime.FindSavedScene();
    const world::IComponentPool* const Pool = Saved != nullptr ? Saved->FindPoolByName(Component) : nullptr;
    const world::EntityId InFile = Saved != nullptr ? Saved->FindEntityByUuid(Id) : world::EntityId{};
    if (Pool != nullptr && InFile.IsValid() && Pool->Contains(InFile)) {
        Fields = Pool->SerializeEntityJson(InFile, core::FieldFilter::Saved).value_or(core::Json::MakeObject());
    }
    if (const auto Changed = Edits.ChangedFields.find(std::string(Component)); Changed != Edits.ChangedFields.end()) {
        for (const auto& [Field, Value] : Changed->second.Members()) {
            Fields[Field] = Value;
        }
    }
    return Fields;
}

[[nodiscard]] core::Result<std::optional<std::vector<u8>>> ReadPrefabFileBytes(
    const platform::VirtualFileSystem& Vfs,
    const std::string& LogicalPath
) {
    core::Result<std::vector<u8>> Bytes =
        platform::ReadFileBytes(platform::Utf8ToPath(Vfs.ResolveMountedWritePath(LogicalPath)));
    if (!Bytes) {
        if (Bytes.error().Code == core::ErrorCode::NotFound) {
            return std::optional<std::vector<u8>>{};
        }
        return core::Fail(std::move(Bytes).error());
    }
    return std::optional(*std::move(Bytes));
}

core::Result<void> RestoreFile(const std::filesystem::path& Physical, const std::optional<std::vector<u8>>& Before) {
    if (Before.has_value()) {
        return platform::WriteFileAtomic(Physical, *Before);
    }
    std::error_code Error;
    std::filesystem::remove(Physical, Error);
    if (std::filesystem::exists(Physical, Error)) {
        return core::Fail(core::ErrorCode::IoFailed, "it cannot be removed");
    }
    return {};
}

}  // namespace

std::vector<std::filesystem::path> ListMissingFolders(const std::filesystem::path& File) {
    std::vector<std::filesystem::path> Missing;
    std::error_code Error;
    for (std::filesystem::path Folder = File.parent_path(); !Folder.empty() && !std::filesystem::exists(Folder, Error);
         Folder = Folder.parent_path()) {
        Missing.push_back(Folder);
    }
    return Missing;
}

std::string UndoResult::Describe() const {
    std::vector<std::string> Done;
    if (EntitiesRestored > 0u) {
        Done.push_back(std::format("{} entities put back", EntitiesRestored));
    }
    if (EntitiesRemoved > 0u) {
        Done.push_back(std::format("{} spawned entities removed", EntitiesRemoved));
    }
    for (const std::string& Field : TuningFieldsRestored) {
        Done.push_back(std::format("tuning '{}' restored", Field));
    }
    if (MaterialsRestored) {
        Done.emplace_back("material looks restored");
    }
    for (const std::string& Path : ParticleEffectsRestored) {
        Done.push_back(std::format("particle effect '{}' restored", Path));
    }
    if (PrefabFilesRestored > 0u) {
        Done.push_back(std::format("{} prefab files restored", PrefabFilesRestored));
    }
    std::string Text = Done.empty() ? std::string("nothing left to change") : Done.front();
    for (usize Index = 1; Index < Done.size(); ++Index) {
        Text += "; " + Done[Index];
    }
    return Text;
}

UndoStep::UndoStep(EditSource InSource, u64 InGroup, const runtime::Runtime& SourceRuntime)
    : Source(std::move(InSource))
    , Group(InGroup)
    , SceneGeneration(SourceRuntime.GetSceneGeneration())
    , Opening(SourceRuntime.GetSceneEdits().GetOpening())
    , FileRevision(SourceRuntime.GetSceneEdits().GetFileRevision()) {}

void UndoStep::RecordBeforeSceneEditsChange(const runtime::Runtime& SourceRuntime, const core::Uuid& Id) {
    const world::SceneEditSet::EntityEdits* const Edits = SourceRuntime.GetSceneEdits().FindEntityEdits(Id);
    SceneEditsBefore.try_emplace(Id, Edits != nullptr ? *Edits : world::SceneEditSet::EntityEdits{});
}

UndoStep::EntityBefore& UndoStep::Touch(const runtime::Runtime& SourceRuntime, const core::Uuid& Id) {
    RecordBeforeSceneEditsChange(SourceRuntime, Id);
    const auto Found = std::ranges::find(Entities, Id, &EntityBefore::Id);
    return Found != Entities.end() ? *Found : Entities.emplace_back(EntityBefore{.Id = Id});
}

void UndoStep::RecordBeforeComponentFields(
    const runtime::Runtime& SourceRuntime,
    world::EntityId Entity,
    std::string_view Component,
    std::span<const std::string> Fields
) {
    const world::World& SourceWorld = SourceRuntime.GetWorld();
    EntityBefore& Record = Touch(SourceRuntime, SourceWorld.GetUuid(Entity));
    if (Record.Kind == ChangeKind::Added) {
        return;
    }
    auto [Iterator, Inserted] = Record.Components.try_emplace(std::string(Component));
    ComponentBefore& Before = Iterator->second;
    const core::Json Value = ReadComponent(SourceWorld, Entity, Component);
    if (Inserted) {
        Before.Kind = Value.IsNull() ? ChangeKind::Added : ChangeKind::Edited;
    }
    if (Before.Kind != ChangeKind::Edited) {
        return;
    }
    core::JsonObjectReader Reader(Value, std::string(Component), core::JsonObjectReader::UnknownKeys::Allow);
    std::optional<core::Json> InScene;
    for (const std::string& Field : Fields) {
        if (!Reader.Has(Field) || Before.Fields.Contains(Field)) {
            continue;
        }
        Reader.Read(Field, Before.Fields[Field]);
        if (!InScene.has_value()) {
            InScene = ReadSceneFields(SourceRuntime, Record.Id, Component, SceneEditsBefore.at(Record.Id));
        }
        if (const core::Json* const Kept = InScene->Find(Field); Kept != nullptr && *Kept != Before.Fields[Field]) {
            Before.SceneFields[Field] = *Kept;
        }
    }
}

void UndoStep::ForgetUnchanged(runtime::Runtime& TargetRuntime) const {
    if (SceneEditsBefore.empty() || !IsOfCurrentScene(TargetRuntime)) {
        return;
    }
    if (const world::World* const Saved = TargetRuntime.FindSavedScene(); Saved != nullptr) {
        for (const auto& [Id, Before] : SceneEditsBefore) {
            TargetRuntime.GetSceneEdits().ForgetUnchanged(*Saved, Id);
        }
    }
}

void UndoStep::RecordBeforeComponentRemoved(
    const runtime::Runtime& SourceRuntime,
    world::EntityId Entity,
    std::string_view Component
) {
    const world::World& SourceWorld = SourceRuntime.GetWorld();
    EntityBefore& Record = Touch(SourceRuntime, SourceWorld.GetUuid(Entity));
    if (Record.Kind == ChangeKind::Added) {
        return;
    }
    auto [Iterator, Inserted] = Record.Components.try_emplace(std::string(Component));
    ComponentBefore& Before = Iterator->second;
    const core::Json Value = ReadComponent(SourceWorld, Entity, Component);
    if (Inserted) {
        Before.Kind = Value.IsNull() ? ChangeKind::Added : ChangeKind::Edited;
    }
    if (Before.Kind == ChangeKind::Edited && !Value.IsNull()) {
        Before.Kind = ChangeKind::Removed;
        Before.Whole = Value;
    }
}

void UndoStep::RecordBeforeName(const runtime::Runtime& SourceRuntime, world::EntityId Entity) {
    const world::World& SourceWorld = SourceRuntime.GetWorld();
    EntityBefore& Record = Touch(SourceRuntime, SourceWorld.GetUuid(Entity));
    if (Record.Kind == ChangeKind::Added || Record.Name.has_value()) {
        return;
    }
    const auto* Name = SourceWorld.TryGet<world::NameComponent>(Entity);
    Record.Name = Name != nullptr ? Name->Name : std::string();
}

void UndoStep::RecordBeforeEntityDespawned(const runtime::Runtime& SourceRuntime, world::EntityId Entity) {
    const world::World& SourceWorld = SourceRuntime.GetWorld();
    EntityBefore& Record = Touch(SourceRuntime, SourceWorld.GetUuid(Entity));
    if (Record.Kind != ChangeKind::Edited) {
        return;
    }
    core::Json Whole = SourceWorld.SerializeEntity(Entity, core::FieldFilter::Saved);
    const core::Json Live = SourceWorld.SerializeEntity(Entity, core::FieldFilter::Editable);
    core::JsonObjectReader LiveReader(Live, "entity", core::JsonObjectReader::UnknownKeys::Allow);
    core::Json LiveComponents = core::Json::MakeObject();
    LiveReader.Read("components", LiveComponents);
    if (LiveComponents.IsObject()) {
        for (const auto& [Component, Values] : LiveComponents.Members()) {
            if (!Whole["components"].Contains(Component)) {
                continue;
            }
            core::Json& Target = Whole["components"][Component];
            for (const auto& [Field, Value] : Values.Members()) {
                Target[Field] = Value;
            }
        }
    }
    Record.Kind = ChangeKind::Removed;
    Record.Whole = std::move(Whole);
    Record.DestroyedSlot = Entity.Index;
    if (const auto Instance = world::FindPrefabInstanceOf(SourceWorld, Entity); Instance && Instance->Root != Entity) {
        Record.PrefabLocalUuid = Instance->LocalUuid;
    }
    Record.SpawnedAtRuntime = SourceWorld.IsSpawnedAtRuntime(Entity);
}

void UndoStep::RecordBeforeEntitySpawned(
    const runtime::Runtime& SourceRuntime,
    const core::Uuid& Id,
    bool SpawnedAtRuntime
) {
    RecordBeforeSceneEditsChange(SourceRuntime, Id);
    if (std::ranges::find(Entities, Id, &EntityBefore::Id) == Entities.end()) {
        Entities.push_back(EntityBefore{.Id = Id, .Kind = ChangeKind::Added, .SpawnedAtRuntime = SpawnedAtRuntime});
    }
}

void UndoStep::RecordAfterTuningPatch(std::string_view Domain, const core::Json& Before, const core::Json& Now) {
    const auto Fields = TuningFieldsBefore.try_emplace(std::string(Domain), core::Json::MakeObject()).first;
    KeepFirstValueOfChanged(Fields->second, Before, Now);
}

void UndoStep::RecordAfterMaterialChange(
    std::string_view Path,
    const core::Json& LookBefore,
    const core::Json& LookNow
) {
    const auto Fields = LookFieldsBefore.try_emplace(std::string(Path), core::Json::MakeObject()).first;
    KeepFirstValueOfChanged(Fields->second, LookBefore, LookNow);
}

void UndoStep::RecordAfterParticleEffectEdit(std::string_view Path, const core::Json& Before, const core::Json& Now) {
    ParticleEffectEdits.try_emplace(std::string(Path), ParticleEffectEdit{.Before = Before}).first->second.After = Now;
}

void UndoStep::RecordBeforePrefabFileWrite(const platform::VirtualFileSystem& Vfs, const std::string& LogicalPath) {
    if (!PrefabFileEdits.contains(LogicalPath)) {
        PrefabFileEdits.emplace(
            LogicalPath,
            PrefabFileEdit{
                .Before = ReadPrefabFileBytes(Vfs, LogicalPath),
                .NewFolders = ListMissingFolders(platform::Utf8ToPath(Vfs.ResolveMountedWritePath(LogicalPath))),
            }
        );
    }
}

void UndoStep::RecordNewPrefabFile(
    const platform::VirtualFileSystem& Vfs,
    const std::string& LogicalPath,
    std::vector<std::filesystem::path> NewFolders
) {
    PrefabFileEdits.try_emplace(LogicalPath, PrefabFileEdit{.NewFolders = std::move(NewFolders)});
    RecordAfterPrefabFileWrite(Vfs, LogicalPath);
}

void UndoStep::RecordAfterPrefabFileWrite(const platform::VirtualFileSystem& Vfs, const std::string& LogicalPath) {
    PrefabFileEdits.at(LogicalPath).After = ReadPrefabFileBytes(Vfs, LogicalPath);
}

bool UndoStep::IsEmpty() const noexcept {
    return Entities.empty() && TuningFieldsBefore.empty() && LookFieldsBefore.empty() && ParticleEffectEdits.empty() &&
        PrefabFileEdits.empty();
}

bool UndoStep::IsOfCurrentScene(const runtime::Runtime& TargetRuntime) const noexcept {
    return Opening == TargetRuntime.GetSceneEdits().GetOpening();
}

bool UndoStep::WaitsForStop(const runtime::Runtime& TargetRuntime) const noexcept {
    const world::SceneEditSet* const Left = TargetRuntime.TryGetEditsOfLeftScene();
    return Left != nullptr && ChangesScene() && Opening == Left->GetOpening();
}

bool UndoStep::CanGoBackByEdits(const runtime::Runtime& TargetRuntime) const noexcept {
    return !Entities.empty() && SceneGeneration != TargetRuntime.GetSceneGeneration() &&
        FileRevision == TargetRuntime.GetSceneEdits().GetFileRevision();
}

void UndoStep::GoBackByEdits(runtime::Runtime& TargetRuntime, UndoResult& Result) const {
    world::SceneEditSet Earlier = TargetRuntime.GetSceneEdits();
    Earlier.GoBackTo(SceneEditsBefore);
    if (const core::Result<void> Changed = TargetRuntime.ChangeSceneEditsTo(Earlier); !Changed) {
        Result.Problems.push_back(std::format("The scene: {}", Changed.error().Message));
        return;
    }
    const world::World& World = TargetRuntime.GetWorld();
    for (const EntityBefore& Before : Entities) {
        if (Before.Kind == ChangeKind::Added) {
            ++Result.EntitiesRemoved;
        } else if (World.IsAlive(World.FindEntityByUuid(Before.Id))) {
            ++Result.EntitiesRestored;
        } else {
            Result.Problems.push_back(
                std::format("Entity {} is gone (the game removed it), so its changes stay undone", Before.Id.ToString())
            );
        }
    }
}

bool UndoStep::SharesTargetWith(const UndoStep& Other) const {
    const auto SharesKey = [](const auto& Mine, const auto& Others) {
        return std::ranges::any_of(Mine, [&Others](const auto& Entry) {
            return Others.contains(Entry.first);
        });
    };
    return SharesKey(TuningFieldsBefore, Other.TuningFieldsBefore) ||
        SharesKey(LookFieldsBefore, Other.LookFieldsBefore) ||
        SharesKey(ParticleEffectEdits, Other.ParticleEffectEdits) ||
        SharesKey(PrefabFileEdits, Other.PrefabFileEdits) || SharesKey(SceneEditsBefore, Other.SceneEditsBefore);
}

bool UndoStep::Changed(const core::Uuid& Entity, std::string_view Component, std::string_view Field) const {
    const auto Found = std::ranges::find(Entities, Entity, &EntityBefore::Id);
    if (Found == Entities.end()) {
        return false;
    }
    if (Found->Kind != ChangeKind::Edited) {
        return true;
    }
    if (Component.empty()) {
        return Found->Name.has_value();
    }
    const auto Before = Found->Components.find(Component);
    return Before != Found->Components.end() &&
        (Before->second.Kind != ChangeKind::Edited || Before->second.Fields.Contains(Field));
}

UndoSummary UndoStep::Summarize(const runtime::Runtime& TargetRuntime) const {
    return UndoSummary{
        .EntityCount = static_cast<u32>(Entities.size()),
        .TuningDomainCount = static_cast<u32>(TuningFieldsBefore.size()),
        .ChangedMaterials = !LookFieldsBefore.empty(),
        .ParticleEffectCount = static_cast<u32>(ParticleEffectEdits.size()),
        .PrefabFileCount = static_cast<u32>(PrefabFileEdits.size()),
        .SceneReplaced = ChangesScene() && !IsOfCurrentScene(TargetRuntime),
    };
}

std::vector<UndoChange> UndoStep::ListEntityChanges(
    const world::World& SourceWorld,
    world::EntityId Entity,
    const EntityBefore& Before
) {
    const bool Alive = SourceWorld.IsAlive(Entity);
    const auto* const Name = Alive ? SourceWorld.TryGet<world::NameComponent>(Entity) : nullptr;
    std::string Target = Name != nullptr && !Name->Name.empty() ? Name->Name : Before.Id.ToString();
    if (!Alive && Before.Kind == ChangeKind::Removed) {
        Target = Before.Whole.StringOr("name", Target);
    }
    if (Before.Kind == ChangeKind::Added) {
        return {{.Target = Target, .What = "spawned", .Before = "-", .Now = Alive ? "exists" : "gone"}};
    }
    if (Before.Kind == ChangeKind::Removed) {
        return {{.Target = Target, .What = "removed", .Before = "exists", .Now = Alive ? "exists" : "gone"}};
    }
    std::vector<UndoChange> Changes;
    if (Before.Name.has_value()) {
        Changes.push_back(
            {.Target = Target, .What = "name", .Before = *Before.Name, .Now = Name != nullptr ? Name->Name : "-"}
        );
    }
    for (const auto& [Component, Values] : Before.Components) {
        const core::Json Now = Alive ? ReadComponent(SourceWorld, Entity, Component) : core::Json{};
        if (Values.Kind == ChangeKind::Added) {
            Changes.push_back(
                {.Target = Target, .What = Component, .Before = "-", .Now = Now.IsNull() ? "-" : "added"}
            );
        } else if (Values.Kind == ChangeKind::Removed) {
            Changes.push_back(
                {.Target = Target, .What = Component, .Before = "present", .Now = Now.IsNull() ? "removed" : "present"}
            );
        } else {
            for (const auto& [Field, Value] : Values.Fields.Members()) {
                Changes.push_back({
                    .Target = Target,
                    .What = std::format("{}.{}", Component, Field),
                    .Before = core::ToCompactJsonText(Value),
                    .Now = FieldText(Now, Field),
                });
            }
        }
    }
    return Changes;
}

std::vector<UndoChange> UndoStep::ListChanges(runtime::Runtime& TargetRuntime) const {
    const world::World& SourceWorld = TargetRuntime.GetWorld();
    const bool SameScene = IsOfCurrentScene(TargetRuntime);
    std::vector<UndoChange> Changes;
    for (const EntityBefore& Before : Entities) {
        const world::EntityId Entity = SameScene ? SourceWorld.FindEntityByUuid(Before.Id) : world::EntityId{};
        std::ranges::move(ListEntityChanges(SourceWorld, Entity, Before), std::back_inserter(Changes));
    }
    const auto ListFields = [&Changes](const std::string& Target, const core::Json& Before, const core::Json& Now) {
        for (const auto& [Field, Value] : Before.Members()) {
            Changes.push_back({
                .Target = Target,
                .What = Field,
                .Before = Value.IsNull() ? "-" : core::ToCompactJsonText(Value),
                .Now = FieldText(Now, Field),
            });
        }
    };
    for (const auto& [Domain, Fields] : TuningFieldsBefore) {
        ListFields("tuning " + Domain, Fields, SourceWorld.TuningToJson(Domain, core::FieldFilter::Editable));
    }
    for (const auto& [Path, Fields] : LookFieldsBefore) {
        ListFields("material " + Path, Fields, runtime::DescribeMaterialLook(TargetRuntime, Path));
    }
    for (const auto& [Path, Edit] : ParticleEffectEdits) {
        Changes.push_back({.Target = "particle effect", .What = Path, .Before = "before", .Now = "changed"});
    }
    for (const auto& [Path, Edit] : PrefabFileEdits) {
        Changes.push_back(
            {.Target = "prefab file",
             .What = Path,
             .Before = !Edit.Before || Edit.Before->has_value() ? "written" : "-",
             .Now = "changed"}
        );
    }
    return Changes;
}

void UndoStep::RecordPresentOf(const runtime::Runtime& SourceRuntime, const EntityBefore& Before) {
    const world::World& SourceWorld = SourceRuntime.GetWorld();
    const world::EntityId Entity = SourceWorld.FindEntityByUuid(Before.Id);
    if (!SourceWorld.IsAlive(Entity)) {
        if (Before.Kind == ChangeKind::Removed) {
            RecordBeforeEntitySpawned(SourceRuntime, Before.Id, Before.SpawnedAtRuntime);
        }
        return;
    }
    if (Before.Kind != ChangeKind::Edited) {
        for (const world::EntityId Member : SourceWorld.CollectWithDescendants(Entity)) {
            RecordBeforeEntityDespawned(SourceRuntime, Member);
        }
        return;
    }
    for (const auto& [Component, Values] : Before.Components) {
        if (Values.Kind != ChangeKind::Edited) {
            RecordBeforeComponentRemoved(SourceRuntime, Entity, Component);
            continue;
        }
        std::vector<std::string> Fields;
        for (const auto& [Field, Value] : Values.Fields.Members()) {
            Fields.push_back(Field);
        }
        RecordBeforeComponentFields(SourceRuntime, Entity, Component, Fields);
    }
    if (Before.Name.has_value()) {
        RecordBeforeName(SourceRuntime, Entity);
    }
}

UndoStep UndoStep::MakeInverse(runtime::Runtime& TargetRuntime) const {
    const world::World& SourceWorld = TargetRuntime.GetWorld();
    UndoStep Inverse(Source, Group, TargetRuntime);
    for (const auto& [Id, Edits] : SceneEditsBefore) {
        Inverse.RecordBeforeSceneEditsChange(TargetRuntime, Id);
    }
    for (const EntityBefore& Before : Entities) {
        Inverse.RecordPresentOf(TargetRuntime, Before);
        const auto Recorded = std::ranges::find(Inverse.Entities, Before.Id, &EntityBefore::Id);
        if (Recorded != Inverse.Entities.end() && !Recorded->PrefabLocalUuid.IsValid()) {
            Recorded->PrefabLocalUuid = Before.PrefabLocalUuid;
        }
    }
    for (const auto& [Domain, Fields] : TuningFieldsBefore) {
        const core::Json Now = SourceWorld.TuningToJson(Domain, core::FieldFilter::Editable);
        Inverse.TuningFieldsBefore.emplace(Domain, SelectFields(Now, Fields));
    }
    for (const auto& [Path, Fields] : LookFieldsBefore) {
        Inverse.LookFieldsBefore.emplace(
            Path,
            SelectFields(runtime::DescribeMaterialLook(TargetRuntime, Path), Fields)
        );
    }
    for (const auto& [Path, Edit] : PrefabFileEdits) {
        Inverse.RecordBeforePrefabFileWrite(TargetRuntime.GetVfs(), Path);
    }
    return Inverse;
}

void UndoStep::RestoreComponent(
    runtime::Runtime& TargetRuntime,
    world::EntityId Entity,
    const std::string& Component,
    const ComponentBefore& Before,
    UndoResult& Result
) {
    world::World& TargetWorld = TargetRuntime.GetWorld();
    const std::string EntityText = TargetWorld.GetUuid(Entity).ToString();
    const world::IComponentPool* Pool = TargetWorld.FindPoolByName(Component);
    if (Pool == nullptr) {
        return;
    }
    if (Before.Kind == ChangeKind::Added) {
        if (Pool->Contains(Entity)) {
            const std::vector<std::string> Names{Component};
            if (const core::Result<void> Removed = TargetWorld.RemoveEntityComponentsByName(Entity, Names); !Removed) {
                Result.Problems.push_back(
                    std::format(
                        "Could not remove {} from entity {}: {}",
                        Component,
                        EntityText,
                        Removed.error().Message
                    )
                );
            }
        }
        return;
    }
    core::Json Patch = Before.Kind == ChangeKind::Removed ? Before.Whole : core::Json::MakeObject();
    if (!Pool->Contains(Entity) && Patch.IsEmpty()) {
        Result.Problems.push_back(std::format("{} of entity {} is gone", Component, EntityText));
        return;
    }
    for (const auto& [Field, Value] : Before.Fields.Members()) {
        Patch[Field] = Value;
    }
    if (Patch.IsEmpty()) {
        return;
    }
    if (const core::Result<void> Applied =
            TargetRuntime
                .EditEntityComponents(Entity, core::Json{{Component, std::move(Patch)}}, core::FieldFilter::All);
        !Applied) {
        Result.Problems.push_back(std::format("{} of entity {}: {}", Component, EntityText, Applied.error().Message));
    }
}

void UndoStep::SpawnDespawnedAgain(world::World& TargetWorld, const EntityBefore& Before, UndoResult& Result) {
    core::JsonObjectReader DespawnedReader(Before.Whole, "entity", core::JsonObjectReader::UnknownKeys::Allow);
    std::string Name;
    core::Json Components;
    DespawnedReader.Read("name", Name);
    DespawnedReader.Read("components", Components);
    const world::EntityId Entity = TargetWorld.SpawnWithUuid(Name, Before.Id);
    if (!Entity.IsValid()) {
        Result.Problems.push_back(
            std::format("Entity {} cannot come back: another entity has its uuid now", Before.Id.ToString())
        );
        return;
    }
    if (Before.SpawnedAtRuntime) {
        TargetWorld.AddOrReplace<world::RuntimeSpawnedComponent>(Entity);
    }
    if (!Components.IsNull()) {
        if (const core::Result<void> Applied =
                TargetWorld.ApplyEntityComponentsJson(Entity, Components, core::FieldFilter::All);
            !Applied) {
            Result.Problems.push_back(std::format("Entity {} came back incomplete: {}", Name, Applied.error().Message));
        }
    }
}

void UndoStep::RestoreEntity(runtime::Runtime& TargetRuntime, const EntityBefore& Before, UndoResult& Result) {
    world::World& TargetWorld = TargetRuntime.GetWorld();
    const world::EntityId Entity = TargetWorld.FindEntityByUuid(Before.Id);
    if (!TargetWorld.IsAlive(Entity)) {
        if (Before.Kind != ChangeKind::Removed) {
            Result.Problems.push_back(
                std::format("Entity {} is gone (the game removed it), so its changes stay undone", Before.Id.ToString())
            );
        }
        return;
    }
    for (const auto& [Component, Values] : Before.Components) {
        RestoreComponent(TargetRuntime, Entity, Component, Values, Result);
    }
    if (Before.Name.has_value()) {
        TargetWorld.AddOrReplace<world::NameComponent>(Entity).Name = *Before.Name;
    }
    ++Result.EntitiesRestored;
}

// A despawn takes the children along, also those put under the entity after the step.
void UndoStep::RemoveWithDescendants(runtime::Runtime& TargetRuntime, world::EntityId Root, UndoResult& Result) const {
    world::World& TargetWorld = TargetRuntime.GetWorld();
    const std::vector<world::EntityId> Members = TargetWorld.CollectWithDescendants(Root);
    for (const world::EntityId Member : Members) {
        const bool OfStep = std::ranges::contains(Entities, TargetWorld.GetUuid(Member), &EntityBefore::Id);
        if (!OfStep && world::IsPrefabInstanceMember(TargetWorld, Member)) {
            continue;
        }
        world::RecordDespawnedWith(TargetRuntime.GetSceneEdits(), TargetWorld, Member, Members);
        if (!OfStep) {
            const auto* const Name = std::as_const(TargetWorld).TryGet<world::NameComponent>(Member);
            Result.Problems.push_back(
                std::format(
                    "Entity '{}' ({}) was put under a removed entity later, so it is gone as well",
                    Name != nullptr ? Name->Name : std::string{},
                    TargetWorld.GetUuid(Member).ToString()
                )
            );
        }
    }
    TargetWorld.Despawn(Root);
}

// What the step spawned goes last: by then every entity that was there before hangs under its old parent again.
void UndoStep::RestoreEntities(runtime::Runtime& TargetRuntime, UndoResult& Result) const {
    world::World& TargetWorld = TargetRuntime.GetWorld();
    for (const EntityBefore& Before : Entities) {
        const bool GameRemovedIt = !TargetWorld.IsAlive(TargetWorld.FindEntityByUuid(Before.Id));
        if (GameRemovedIt && Before.Kind == ChangeKind::Added && !Before.SpawnedAtRuntime) {
            TargetRuntime.GetSceneEdits().RecordDespawned(Before.Id, {});
        }
    }
    for (const EntityBefore& Before : Entities) {
        const world::EntityId Replacement = TargetWorld.FindEntityByUuid(Before.Id);
        if (Before.Kind == ChangeKind::Removed && TargetWorld.IsAlive(Replacement)) {
            RemoveWithDescendants(TargetRuntime, Replacement, Result);
        }
    }
    std::vector<const EntityBefore*> Gone;
    for (const EntityBefore& Before : Entities) {
        if (Before.Kind == ChangeKind::Removed) {
            Gone.push_back(&Before);
        }
    }
    std::ranges::sort(Gone, {}, &EntityBefore::DestroyedSlot);
    for (const EntityBefore* const Before : Gone) {
        SpawnDespawnedAgain(TargetWorld, *Before, Result);
    }
    for (const EntityBefore& Before : std::views::reverse(Entities)) {
        if (Before.Kind != ChangeKind::Added) {
            RestoreEntity(TargetRuntime, Before, Result);
        }
    }
    for (const EntityBefore& Before : std::views::reverse(Entities)) {
        const world::EntityId Entity = TargetWorld.FindEntityByUuid(Before.Id);
        if (Before.Kind == ChangeKind::Added && TargetWorld.IsAlive(Entity)) {
            RemoveWithDescendants(TargetRuntime, Entity, Result);
            ++Result.EntitiesRemoved;
        }
    }
    TargetWorld.SyncTransforms();
}

void UndoStep::RecordRevivedAsSceneEdit(
    const world::World& RestoredWorld,
    const EntityBefore& Revived,
    world::SceneEditSet& SceneEdits
) const {
    const core::Uuid& Id = Revived.Id;
    const world::EntityId Entity = RestoredWorld.FindEntityByUuid(Id);
    const world::SceneEditSet::EntityEdits* const Now = SceneEdits.FindEntityEdits(Id);
    const bool RemovalIsUnsaved = (Now != nullptr && Now->Kind == world::EntityEditKind::Despawned) ||
        FileRevision == SceneEdits.GetFileRevision();
    // The scene file never lists the parts of a prefab instance, so none of them is a new entity of the scene.
    if (!RemovalIsUnsaved && !world::IsPrefabInstanceMember(RestoredWorld, Entity)) {
        SceneEdits.RecordSpawn(RestoredWorld, Entity, Revived.PrefabLocalUuid);
        return;
    }
    SceneEdits.SetEntityEdits(Id, SceneEditsBefore.at(Id));
}

void UndoStep::RecordRestoredAsSceneEdits(runtime::Runtime& TargetRuntime) const {
    const world::World& RestoredWorld = TargetRuntime.GetWorld();
    world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    for (const EntityBefore& Before : Entities) {
        const world::EntityId Entity = RestoredWorld.FindEntityByUuid(Before.Id);
        if (!RestoredWorld.IsAlive(Entity)) {
            continue;
        }
        if (Before.Kind == ChangeKind::Removed) {
            RecordRevivedAsSceneEdit(RestoredWorld, Before, SceneEdits);
            continue;
        }
        for (const auto& [Component, Values] : Before.Components) {
            if (Values.Kind == ChangeKind::Added) {
                SceneEdits.RecordComponentRemoved(RestoredWorld, Entity, Component);
                continue;
            }
            std::vector<std::string> Fields;
            for (const core::Json* const Changed : {&Values.Fields, &Values.Whole}) {
                if (Changed->IsObject()) {
                    for (const auto& [Field, Value] : Changed->Members()) {
                        Fields.push_back(Field);
                    }
                }
            }
            SceneEdits.RecordFields(RestoredWorld, Entity, Component, Fields);
            if (!Values.SceneFields.IsEmpty()) {
                SceneEdits.ReplaceRecordedFields(Before.Id, core::Json{{Component, Values.SceneFields}});
            }
        }
        if (Before.Name.has_value()) {
            SceneEdits.RecordName(RestoredWorld, Entity);
        }
    }
}

core::Result<void> UndoStep::RevertParticleEffect(
    runtime::Runtime& TargetRuntime,
    const std::string& Path,
    const ParticleEffectEdit& Edit,
    UndoStep& Inverse
) {
    const core::Result<runtime::ParticleEffectState> Before = TargetRuntime.GetParticleEffectEdits().Read(Path);
    if (!Before) {
        return core::Fail(Before.error());
    }
    if (core::Result<void> Reverted = TargetRuntime.GetParticleEffectEdits().Revert(Path, Edit.Before, Edit.After);
        !Reverted) {
        return Reverted;
    }
    const core::Result<runtime::ParticleEffectState> Now = TargetRuntime.GetParticleEffectEdits().Read(Path);
    if (!Now) {
        return core::Fail(Now.error());
    }
    Inverse.RecordAfterParticleEffectEdit(Path, Before->Root, Now->Root);
    return {};
}

core::Result<void> UndoStep::RestorePrefabFile(
    runtime::Runtime& TargetRuntime,
    const std::string& Path,
    const PrefabFileEdit& Edit
) const {
    const platform::VirtualFileSystem& Vfs = TargetRuntime.GetVfs();
    const core::Result<std::optional<std::vector<u8>>> Now = ReadPrefabFileBytes(Vfs, Path);
    for (const core::Result<std::optional<std::vector<u8>>>* const Read : {&Edit.Before, &Edit.After, &Now}) {
        if (!*Read) {
            return core::Fail(Read->error());
        }
    }
    if (*Now != *Edit.After) {
        return core::Fail(core::ErrorCode::Refused, "it was changed since, so it stays as it is");
    }
    const bool SavedSince = FileRevision != TargetRuntime.GetSceneEdits().GetFileRevision();
    if (!Edit.Before->has_value() && SavedSince) {
        return core::Fail(core::ErrorCode::Refused, "it stays, because a scene saved since may use it");
    }
    if (core::Result<void> Restored =
            RestoreFile(platform::Utf8ToPath(Vfs.ResolveMountedWritePath(Path)), *Edit.Before);
        !Restored) {
        return Restored;
    }
    for (const std::filesystem::path& Folder : Edit.NewFolders) {
        std::error_code StillUsed;
        std::filesystem::remove(Folder, StillUsed);
    }
    world::World& TargetWorld = TargetRuntime.GetWorld();
    const core::PrefabPath Prefab(core::PathText{Path});
    if (!Edit.Before->has_value()) {
        TargetWorld.GetPrefabs().Forget(Prefab);
        return {};
    }
    const core::Result<core::Json> File = Vfs.ReadJson(Path);
    return File ? TargetRuntime.ReloadPrefab(Prefab, *File) : core::Fail(File.error());
}

// Which entities are parts of a prefab instance, and so not of the scene file, is known only from the loaded prefab. So
// the files that come back are there before the entities, and the files that go away stay until after them.
void UndoStep::RestorePrefabFiles(
    runtime::Runtime& TargetRuntime,
    bool ExistedBefore,
    UndoStep& Inverse,
    UndoResult& Result
) const {
    for (const auto& [Path, Edit] : PrefabFileEdits) {
        const bool Existed = !Edit.Before || Edit.Before->has_value();
        if (Existed != ExistedBefore) {
            continue;
        }
        if (const core::Result<void> Restored = RestorePrefabFile(TargetRuntime, Path, Edit); Restored) {
            ++Result.PrefabFilesRestored;
        } else {
            Result.Problems.push_back(std::format("Prefab file '{}': {}", Path, Restored.error().Message));
        }
        Inverse.RecordAfterPrefabFileWrite(TargetRuntime.GetVfs(), Path);
    }
}

UndoStep UndoStep::Restore(runtime::Runtime& TargetRuntime, UndoResult& Result, bool Newest) const {
    UndoStep Inverse = MakeInverse(TargetRuntime);
    RestorePrefabFiles(TargetRuntime, true, Inverse, Result);
    if (Newest && CanGoBackByEdits(TargetRuntime)) {
        GoBackByEdits(TargetRuntime, Result);
    } else {
        RestoreEntities(TargetRuntime, Result);
        RecordRestoredAsSceneEdits(TargetRuntime);
    }
    ForgetUnchanged(TargetRuntime);
    RestorePrefabFiles(TargetRuntime, false, Inverse, Result);
    for (const auto& [Domain, Fields] : TuningFieldsBefore) {
        if (const core::Result<core::Json> Restored = TargetRuntime.PatchTuning(Domain, Fields); !Restored) {
            Result.Problems.push_back(std::format("Tuning '{}': {}", Domain, Restored.error().Message));
        } else {
            for (const auto& [Key, Before] : Fields.Members()) {
                Result.TuningFieldsRestored.push_back(std::format("{}.{}", Domain, Key));
            }
        }
    }
    for (const auto& [Path, Fields] : LookFieldsBefore) {
        if (const core::Result<void> Restored = runtime::RestoreMaterialLook(TargetRuntime, Path, Fields); Restored) {
            Result.MaterialsRestored = true;
        } else {
            Result.Problems.push_back(std::format("Material: {}", Restored.error().Message));
        }
    }
    for (const auto& [Path, Edit] : ParticleEffectEdits) {
        if (const core::Result<void> Reverted = RevertParticleEffect(TargetRuntime, Path, Edit, Inverse); Reverted) {
            Result.ParticleEffectsRestored.push_back(Path);
        } else {
            Result.Problems.push_back(std::format("Particle effect '{}': {}", Path, Reverted.error().Message));
        }
    }
    const world::World& RestoredWorld = TargetRuntime.GetWorld();
    for (const EntityBefore& Before : Entities) {
        if (Before.Kind == ChangeKind::Removed && RestoredWorld.IsAlive(RestoredWorld.FindEntityByUuid(Before.Id))) {
            Result.Revived.push_back(Before.Id);
        }
    }
    return Inverse;
}

u64 UndoStack::BeginGroup(const EditSource& Source, std::vector<std::string> Held) {
    EndGroup(Source);
    OpenGroups.push_back(OpenGroup{.Source = Source, .Id = ++LastGroup, .Held = std::move(Held)});
    return LastGroup;
}

void UndoStack::EndGroup(const EditSource& Source) {
    std::erase_if(OpenGroups, [&Source](const OpenGroup& Group) {
        return Group.Source == Source;
    });
}

bool UndoStack::HasOpenGroup(const EditSource& Source) const {
    return std::ranges::find(OpenGroups, Source, &OpenGroup::Source) != OpenGroups.end();
}

bool UndoStack::IsHeldByOther(std::string_view Edited, const EditSource& Source) const {
    return std::ranges::any_of(OpenGroups, [&](const OpenGroup& Group) {
        return Group.Source != Source && std::ranges::contains(Group.Held, Edited);
    });
}

UndoStep* UndoStack::TryGetOpenStep(const EditSource& Source) {
    const auto Group = std::ranges::find(OpenGroups, Source, &OpenGroup::Source);
    return Group != OpenGroups.end() && !Steps.empty() && Steps.back().GetGroup() == Group->Id ? &Steps.back()
                                                                                               : nullptr;
}

bool UndoStack::IsStillRecordedByOther(const UndoStep& Step, const EditSource& Source) const {
    return Step.GetSource() != Source && std::ranges::contains(OpenGroups, Step.GetGroup(), &OpenGroup::Id);
}

void UndoStack::MoveOpenStepToTop(u64 Group, const runtime::Runtime& SourceRuntime) {
    const auto Mine = std::ranges::find(Steps, Group, &UndoStep::GetGroup);
    if (Mine == Steps.end()) {
        return;
    }
    const auto Later = std::ranges::subrange(std::next(Mine), Steps.end());
    const bool Separate = std::ranges::all_of(Later, [&](const UndoStep& Step) {
        return Step.GetSource().GetKind() == EditSource::Kind::Agent && !Step.SharesTargetWith(*Mine) &&
            Step.SceneGeneration == Mine->SceneGeneration;
    });
    if (!Separate || Mine->SceneGeneration != SourceRuntime.GetSceneGeneration() ||
        Mine->FileRevision != SourceRuntime.GetSceneEdits().GetFileRevision()) {
        return;
    }
    std::rotate(Mine, std::next(Mine), Steps.end());
}

void UndoStack::DropRedo(const EditSource& By) {
    if (!Undone.empty()) {
        AgentDroppedRedo = By.GetKind() == EditSource::Kind::Agent;
        Undone.clear();
    }
}

UndoStep& UndoStack::OpenStep(const EditSource& Source, const runtime::Runtime& SourceRuntime) {
    DropRedo(Source);
    const auto Recording = std::ranges::find(OpenGroups, Source, &OpenGroup::Source);
    if (Source.GetKind() == EditSource::Kind::Person && Recording != OpenGroups.end()) {
        MoveOpenStepToTop(Recording->Id, SourceRuntime);
    }
    if (UndoStep* const Open = TryGetOpenStep(Source); Open != nullptr && Open->IsOfCurrentScene(SourceRuntime)) {
        return *Open;
    }
    PLANA_ASSERT(Recording != OpenGroups.end(), "An edit is recorded only inside its source's open group");
    if (Steps.size() == MaxSteps) {
        Steps.erase(Steps.begin());
    }
    return Steps.emplace_back(Source, Recording->Id, SourceRuntime);
}

bool UndoStack::HasStepOf(u64 Group) const {
    return std::ranges::contains(Steps, Group, &UndoStep::GetGroup);
}

bool UndoStack::HasLaterEditOver(u64 Group) const {
    for (auto Mine = Steps.begin(); Mine != Steps.end(); ++Mine) {
        const bool Covered =
            Mine->GetGroup() == Group && std::any_of(Mine + 1, Steps.end(), [&](const UndoStep& Later) {
                return Later.GetGroup() != Group && Later.SharesTargetWith(*Mine);
            });
        if (Covered) {
            return true;
        }
    }
    return false;
}

const EditSource* UndoStack::FindLastEditor(
    const runtime::Runtime& TargetRuntime,
    const core::Uuid& Entity,
    std::string_view Component,
    std::string_view Field
) const {
    for (const UndoStep& Step : std::views::reverse(Steps)) {
        if (Step.IsOfCurrentScene(TargetRuntime) && Step.Changed(Entity, Component, Field)) {
            return &Step.GetSource();
        }
    }
    return nullptr;
}

UndoResult UndoStack::Undo(runtime::Runtime& TargetRuntime) {
    AgentDroppedRedo = false;
    return RestoreNewest(Steps, Undone, TargetRuntime);
}

UndoResult UndoStack::Redo(runtime::Runtime& TargetRuntime) {
    return RestoreNewest(Undone, Steps, TargetRuntime);
}

UndoResult UndoStack::Revert(usize Index, runtime::Runtime& TargetRuntime, const EditSource& By) {
    if (Index >= Steps.size()) {
        return {};
    }
    UndoResult Result;
    if (Steps[Index].Summarize(TargetRuntime).SceneReplaced) {
        Result.Problems.emplace_back(
            "A scene was loaded, reloaded or cleared since, so the entity and prefab changes of that edit cannot be "
            "taken back"
        );
        return Result;
    }
    UndoStep Inverse = Steps[Index].Restore(TargetRuntime, Result, false);
    const auto Open = std::ranges::find(OpenGroups, By, &OpenGroup::Source);
    Inverse.Source = By;
    Inverse.Group = Open != OpenGroups.end() ? Open->Id : ++LastGroup;
    DropRedo(By);
    if (Steps.size() == MaxSteps) {
        Steps.erase(Steps.begin());
    }
    Steps.push_back(std::move(Inverse));
    return Result;
}

UndoResult UndoStack::RestoreNewest(
    std::vector<UndoStep>& From,
    std::vector<UndoStep>& To,
    runtime::Runtime& TargetRuntime
) {
    if (From.empty()) {
        return {};
    }
    if (From.back().WaitsForStop(TargetRuntime)) {
        UndoResult Waits;
        Waits.Problems.emplace_back("The game is in another scene now; stop playing, then undo this edit");
        return Waits;
    }
    UndoStep Step = std::move(From.back());
    From.pop_back();
    UndoResult Result;
    if (Step.Summarize(TargetRuntime).SceneReplaced) {
        Result.Problems.emplace_back(
            "A scene was loaded, reloaded or cleared, so entity and prefab changes made before that cannot be undone"
        );
        Step.ForgetScene();
        for (std::vector<UndoStep>* const Others : {&From, &To}) {
            for (UndoStep& Other : *Others) {
                if (!Other.IsOfCurrentScene(TargetRuntime) && !Other.WaitsForStop(TargetRuntime)) {
                    Other.ForgetScene();
                }
            }
            std::erase_if(*Others, [](const UndoStep& Other) {
                return Other.IsEmpty();
            });
        }
    }
    if (!Step.IsEmpty()) {
        To.push_back(Step.Restore(TargetRuntime, Result, true));
        world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
        if (!Step.SceneEditsBefore.empty() && Step.FileRevision == SceneEdits.GetFileRevision()) {
            SceneEdits.GoBackTo(Step.SceneEditsBefore);
        }
    }
    return Result;
}

}  // namespace plana::agent
