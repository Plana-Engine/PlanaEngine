#include "plana/agent/AgentUndoJournal.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/agent/MaterialOverrides.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// One component of one entity as it was before the turn.
struct ComponentBefore {
    bool Existed = false;
    // Field key -> value before the turn, for every field the turn set.
    core::Json Fields = core::Json::MakeObject();
    // The whole component when the turn removed it (live-tunable fields), so undo can add it back.
    core::Json Removed;
};

struct EntityBefore {
    core::Uuid Id{};
    bool Existed = true;
    // The name before the turn, when the turn changed it.
    std::optional<std::string> Name;
    // The whole entity when the turn destroyed it (as the scene file would keep it, plus live-tunable fields).
    core::Json Destroyed;
    std::map<std::string, ComponentBefore, std::less<>> Components;
};

// Everything one turn changed, as it was before the turn.
struct TurnRecord {
    world::SceneEditSet SceneEditsBefore;
    std::vector<EntityBefore> Entities;  // first touch order
    std::map<std::string, core::Json, std::less<>> TuningBefore;  // domain -> snapshot (null: no snapshot)
    std::optional<core::Json> MaterialsBefore;
    // Physical path -> file content before the turn (nullopt: the file did not exist).
    std::map<std::string, std::optional<std::string>, std::less<>> PrefabFilesBefore;
    bool SceneReplaced = false;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Entities.empty() && TuningBefore.empty() && !MaterialsBefore.has_value() && PrefabFilesBefore.empty() &&
            !SceneReplaced;
    }
};

[[nodiscard]] core::Json ReadComponent(
    const world::World& SourceWorld,
    world::EntityId Entity,
    std::string_view Component
) {
    const world::IComponentPool* Pool = SourceWorld.FindPoolByName(Component);
    core::Json Value;
    if (Pool == nullptr || !Pool->Contains(Entity) ||
        !Pool->SerializeEntityJson(Entity, Value, core::FieldFlags::LiveTunable)) {
        return core::Json{};
    }
    return Value;
}

// The whole file, or nullopt when it cannot be opened (it does not exist).
std::optional<std::string> ReadWholeFile(const std::string& Path) {
    std::ifstream Stream(platform::Utf8ToPath(Path), std::ios::binary);
    if (!Stream) {
        return std::nullopt;
    }
    return std::string(std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>());
}

// Puts Path back as it was: the old content, or no file.
core::Result<void> RestoreFile(const std::string& Path, const std::optional<std::string>& Before) {
    const std::filesystem::path Physical = platform::Utf8ToPath(Path);
    if (Before.has_value()) {
        return platform::WriteFileAtomic(Physical, core::TextBytes(*Before));
    }
    std::error_code Error;
    std::filesystem::remove(Physical, Error);
    if (std::filesystem::exists(Physical, Error)) {
        return core::Fail(core::ErrorCode::IoFailed, "it cannot be removed");
    }
    return {};
}

}  // namespace

struct AgentUndoJournal::ImplState {
    std::vector<TurnRecord> Turns;
    std::optional<TurnRecord> Current;

    [[nodiscard]] EntityBefore* Find(const core::Uuid& Id) {
        if (!Current.has_value()) {
            return nullptr;
        }
        const auto Found = std::ranges::find(Current->Entities, Id, &EntityBefore::Id);
        return (Found != Current->Entities.end()) ? &*Found : nullptr;
    }

    // The record of an entity that existed before the turn (added on first touch).
    [[nodiscard]] EntityBefore* Touch(const world::World& SourceWorld, world::EntityId Entity) {
        if (!Current.has_value() || !SourceWorld.IsAlive(Entity)) {
            return nullptr;
        }
        TurnRecord& Turn = *Current;
        const core::Uuid Id = SourceWorld.GetUuid(Entity);
        if (EntityBefore* Existing = Find(Id)) {
            return Existing;
        }
        Turn.Entities.push_back(EntityBefore{.Id = Id});
        return &Turn.Entities.back();
    }
};

AgentUndoJournal::AgentUndoJournal()
    : Impl(std::make_unique<ImplState>()) {}

AgentUndoJournal::~AgentUndoJournal() = default;

void AgentUndoJournal::BeginTurn(const runtime::Runtime& SourceRuntime) {
    (void)EndTurn();
    Impl->Current.emplace();
    Impl->Current->SceneEditsBefore = SourceRuntime.GetSceneEdits();
}

bool AgentUndoJournal::EndTurn() {
    if (!Impl->Current.has_value()) {
        return false;
    }
    const bool Kept = !Impl->Current->IsEmpty();
    if (Kept) {
        Impl->Turns.push_back(std::move(*Impl->Current));
        if (Impl->Turns.size() > MaxTurns) {
            Impl->Turns.erase(Impl->Turns.begin());
        }
    }
    Impl->Current.reset();
    return Kept;
}

void AgentUndoJournal::BeforeComponentFields(
    const world::World& SourceWorld,
    world::EntityId Entity,
    std::string_view Component,
    std::span<const std::string> Fields
) {
    EntityBefore* Record = Impl->Touch(SourceWorld, Entity);
    if (Record == nullptr || !Record->Existed) {
        return;  // spawned this turn: undo removes it whole
    }
    auto [Iterator, Inserted] = Record->Components.try_emplace(std::string(Component));
    ComponentBefore& Before = Iterator->second;
    const core::Json Value = ReadComponent(SourceWorld, Entity, Component);
    if (Inserted) {
        Before.Existed = !Value.IsNull();
    }
    if (!Before.Existed || !Before.Removed.IsNull()) {
        return;  // undo removes it, or puts the whole removed component back
    }
    // A component's serialized fields: only the ones this change touches are kept.
    core::JsonObjectReader Reader(Value, std::string(Component), core::JsonObjectReader::UnknownKeys::Allow);
    for (const std::string& Field : Fields) {
        if (Reader.Has(Field) && !Before.Fields.Contains(Field)) {
            Reader.ReadRaw(Field, Before.Fields[Field]);
        }
    }
}

void AgentUndoJournal::BeforeComponentRemoved(
    const world::World& SourceWorld,
    world::EntityId Entity,
    std::string_view Component
) {
    EntityBefore* Record = Impl->Touch(SourceWorld, Entity);
    if (Record == nullptr || !Record->Existed) {
        return;
    }
    auto [Iterator, Inserted] = Record->Components.try_emplace(std::string(Component));
    ComponentBefore& Before = Iterator->second;
    const core::Json Value = ReadComponent(SourceWorld, Entity, Component);
    if (Inserted) {
        Before.Existed = !Value.IsNull();
    }
    if (Before.Existed && Before.Removed.IsNull() && !Value.IsNull()) {
        Before.Removed = Value;  // field changes recorded earlier this turn still apply on top
    }
}

void AgentUndoJournal::BeforeName(const world::World& SourceWorld, world::EntityId Entity) {
    EntityBefore* Record = Impl->Touch(SourceWorld, Entity);
    if (Record == nullptr || !Record->Existed || Record->Name.has_value()) {
        return;
    }
    const auto* Name = SourceWorld.TryGet<world::NameComponent>(Entity);
    Record->Name = Name != nullptr ? Name->Name : std::string();
}

void AgentUndoJournal::BeforeEntityDestroyed(const world::World& SourceWorld, world::EntityId Entity) {
    EntityBefore* Record = Impl->Touch(SourceWorld, Entity);
    if (Record == nullptr || !Record->Existed || !Record->Destroyed.IsNull()) {
        return;
    }
    core::Json Whole = SourceWorld.SerializeEntity(Entity, core::FieldFlags::Serializable);
    const core::Json Live = SourceWorld.SerializeEntity(Entity, core::FieldFlags::LiveTunable);
    core::JsonObjectReader LiveReader(Live, "entity", core::JsonObjectReader::UnknownKeys::Allow);
    core::Json LiveComponents = core::Json::MakeObject();
    LiveReader.ReadRaw("components", LiveComponents);
    if (LiveComponents.IsObject()) {
        for (const auto& [Component, Values] : LiveComponents.Members()) {
            if (!Whole["components"].Contains(Component)) {
                continue;  // runtime-only components come back from their systems
            }
            core::Json& Target = Whole["components"][Component];
            for (const auto& [Field, Value] : Values.Members()) {
                Target[Field] = Value;
            }
        }
    }
    Record->Destroyed = std::move(Whole);
}

void AgentUndoJournal::AfterEntitySpawned(const world::World& SourceWorld, world::EntityId Entity) {
    if (!Impl->Current.has_value() || !SourceWorld.IsAlive(Entity)) {
        return;
    }
    TurnRecord& Turn = *Impl->Current;
    const core::Uuid Id = SourceWorld.GetUuid(Entity);
    if (Impl->Find(Id) == nullptr) {
        Turn.Entities.push_back(EntityBefore{.Id = Id, .Existed = false});
    }
}

void AgentUndoJournal::BeforePrefabFileWrite(const std::string& PhysicalPath) {
    if (!Impl->Current.has_value() || Impl->Current->PrefabFilesBefore.contains(PhysicalPath)) {
        return;
    }
    Impl->Current->PrefabFilesBefore.emplace(PhysicalPath, ReadWholeFile(PhysicalPath));
}

void AgentUndoJournal::BeforeTuningPatch(const runtime::Runtime& SourceRuntime, std::string_view Domain) {
    if (!Impl->Current.has_value() || Impl->Current->TuningBefore.contains(Domain)) {
        return;
    }
    const world::TuningDomainEntry* Entry = SourceRuntime.GetTuningDomainRegistry().Find(Domain);
    if (Entry == nullptr) {
        return;  // the patch fails anyway
    }
    Impl->Current->TuningBefore.emplace(
        std::string(Domain),
        Entry->SnapshotFunction ? Entry->SnapshotFunction() : core::Json{}
    );
}

void AgentUndoJournal::BeforeMaterialChange(const runtime::Runtime& SourceRuntime) {
    if (Impl->Current.has_value() && !Impl->Current->MaterialsBefore.has_value()) {
        Impl->Current->MaterialsBefore = CaptureMaterialOverrides(SourceRuntime);
    }
}

void AgentUndoJournal::NoteSceneReplaced() {
    if (Impl->Current.has_value()) {
        Impl->Current->SceneReplaced = true;
        Impl->Current->Entities.clear();
    }
}

usize AgentUndoJournal::GetTurnCount() const noexcept {
    return Impl->Turns.size();
}

AgentUndoTurnSummary AgentUndoJournal::GetLastTurnSummary() const {
    if (Impl->Turns.empty() || Impl->Current.has_value()) {
        return {};
    }
    const TurnRecord& Turn = Impl->Turns.back();
    return AgentUndoTurnSummary{
        .EntityCount = static_cast<u32>(Turn.Entities.size()),
        .TuningDomainCount = static_cast<u32>(Turn.TuningBefore.size()),
        .ChangedMaterials = Turn.MaterialsBefore.has_value(),
        .PrefabFileCount = static_cast<u32>(Turn.PrefabFilesBefore.size()),
        .SceneReplaced = Turn.SceneReplaced,
    };
}

namespace {

// Puts one entity back as it was before the turn. Adds a problem sentence for anything it cannot put back.
void RestoreEntity(runtime::Runtime& TargetRuntime, const EntityBefore& Before, AgentUndoResult& Result) {
    world::World& TargetWorld = TargetRuntime.GetWorld();
    world::EntityId Entity = TargetWorld.FindEntityByUuid(Before.Id);
    if (!Before.Existed) {
        if (TargetWorld.IsAlive(Entity) && TargetWorld.Despawn(Entity)) {
            ++Result.EntitiesRemoved;
        }
        return;
    }

    if (!TargetWorld.IsAlive(Entity)) {
        if (Before.Destroyed.IsNull()) {
            Result.Problems.push_back(
                std::format("Entity {} is gone (the game removed it), so its changes stay undone", Before.Id.ToString())
            );
            return;
        }
        core::JsonObjectReader DestroyedReader(Before.Destroyed, "entity", core::JsonObjectReader::UnknownKeys::Allow);
        std::string Name;
        core::Json Components;
        DestroyedReader.Read("name", Name);
        DestroyedReader.ReadRaw("components", Components);
        Entity = TargetWorld.SpawnWithUuid(Name, Before.Id);
        if (!Entity.IsValid()) {
            Result.Problems.push_back(
                std::format("Entity {} cannot come back: another entity has its uuid now", Before.Id.ToString())
            );
            return;
        }
        if (!Components.IsNull()) {
            if (const core::Result<void> Applied = TargetWorld.ApplyEntityComponentsJson(Entity, Components);
                !Applied) {
                Result.Problems.push_back(
                    std::format("Entity {} came back incomplete: {}", Name, Applied.error().Message)
                );
            }
        }
    }

    for (const auto& [Component, Values] : Before.Components) {
        const world::IComponentPool* Pool = TargetWorld.FindPoolByName(Component);
        if (Pool == nullptr) {
            continue;
        }
        if (!Values.Existed) {
            if (Pool->Contains(Entity)) {
                const std::vector<std::string> Names{Component};
                if (const core::Result<void> Removed = TargetWorld.RemoveEntityComponentsByName(Entity, Names);
                    !Removed) {
                    Result.Problems.push_back(
                        std::format(
                            "Could not remove {} from entity {}: {}",
                            Component,
                            Before.Id.ToString(),
                            Removed.error().Message
                        )
                    );
                }
            }
            continue;
        }
        core::Json Patch = Values.Removed.IsNull() ? core::Json::MakeObject() : Values.Removed;
        if (!Pool->Contains(Entity) && Patch.IsEmpty()) {
            Result.Problems.push_back(std::format("{} of entity {} is gone", Component, Before.Id.ToString()));
            continue;
        }
        for (const auto& [Field, Value] : Values.Fields.Members()) {
            Patch[Field] = Value;
        }
        if (Patch.IsEmpty()) {
            continue;
        }
        if (const core::Result<void> Applied =
                TargetWorld.ApplyEntityComponentsJson(Entity, core::Json{{Component, std::move(Patch)}});
            !Applied) {
            Result.Problems.push_back(
                std::format("{} of entity {}: {}", Component, Before.Id.ToString(), Applied.error().Message)
            );
        }
    }

    if (Before.Components.contains("Transform")) {
        TargetRuntime.FollowEditedTransform(Entity);
    }

    if (Before.Name.has_value()) {
        TargetWorld.AddOrReplace<world::NameComponent>(Entity).Name = *Before.Name;
    }
    ++Result.EntitiesRestored;
}

}  // namespace

AgentUndoResult AgentUndoJournal::UndoLastTurn(runtime::Runtime& TargetRuntime) {
    (void)EndTurn();
    AgentUndoResult Result;
    if (Impl->Turns.empty()) {
        return Result;
    }
    TurnRecord Turn = std::move(Impl->Turns.back());
    Impl->Turns.pop_back();

    world::World& TargetWorld = TargetRuntime.GetWorld();
    // An entity the turn destroyed and brought back under the same uuid (prefab_create turns the selection into an
    // instance) goes first, with what came with it, so its old self and children can come back.
    for (const EntityBefore& Before : Turn.Entities) {
        const world::EntityId Replacement = TargetWorld.FindEntityByUuid(Before.Id);
        if (Before.Existed && !Before.Destroyed.IsNull() && TargetWorld.IsAlive(Replacement)) {
            (void)TargetWorld.Despawn(Replacement);
        }
    }
    // Newest first: each record holds the values from before the turn, so the order only matters for messages.
    for (const EntityBefore& Before : std::views::reverse(Turn.Entities)) {
        RestoreEntity(TargetRuntime, Before, Result);
    }
    if (!Turn.Entities.empty()) {
        TargetWorld.SyncTransforms();
    }
    if (Turn.SceneReplaced) {
        Result.Problems.emplace_back(
            "A scene was loaded, reloaded or cleared, so entity changes made before that cannot be undone"
        );
    } else {
        TargetRuntime.GetSceneEdits() = std::move(Turn.SceneEditsBefore);
    }

    for (const auto& [Domain, Snapshot] : Turn.TuningBefore) {
        if (Snapshot.IsNull()) {
            Result.Problems.push_back(
                std::format("Tuning '{}' cannot be undone here; reload its file to reset it", Domain)
            );
        } else if (const core::Result<void> Restored = TargetRuntime.ReplaceTuning(Domain, Snapshot); !Restored) {
            Result.Problems.push_back(std::format("Tuning '{}': {}", Domain, Restored.error().Message));
        } else {
            Result.TuningDomainsRestored.push_back(Domain);
        }
    }

    if (Turn.MaterialsBefore.has_value()) {
        const core::Result<void> Restored = RestoreMaterialOverrides(TargetRuntime, *Turn.MaterialsBefore);
        Result.MaterialsRestored = Restored.has_value();
        if (!Restored) {
            Result.Problems.push_back(std::format("Materials: {}", Restored.error().Message));
        }
    }

    for (const auto& [Path, Before] : Turn.PrefabFilesBefore) {
        if (const core::Result<void> Restored = RestoreFile(Path, Before); Restored) {
            ++Result.PrefabFilesRestored;
        } else {
            Result.Problems.push_back(
                std::format("Prefab file '{}' could not be put back: {}", Path, Restored.error().Message)
            );
        }
    }
    if (!Turn.PrefabFilesBefore.empty()) {
        // Spawns read the files again as they are now.
        TargetWorld.GetPrefabs().Clear();
    }
    return Result;
}

void AgentUndoJournal::Clear() noexcept {
    Impl->Turns.clear();
    Impl->Current.reset();
}

}  // namespace plana::agent
