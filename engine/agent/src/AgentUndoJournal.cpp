#include "plana/agent/AgentUndoJournal.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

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
    nlohmann::json Fields = nlohmann::json::object();
    // The whole component when the turn removed it (live-tunable fields), so undo can add it back.
    nlohmann::json Removed;
};

struct EntityBefore {
    core::Uuid Id{};
    bool Existed = true;
    // Name and tag before the turn, when the turn changed them.
    std::optional<std::pair<std::string, std::string>> NameAndTag;
    // The whole entity when the turn destroyed it (as the scene file would keep it, plus live-tunable fields).
    nlohmann::json Destroyed;
    std::map<std::string, ComponentBefore, std::less<>> Components;
};

// Everything one turn changed, as it was before the turn.
struct TurnRecord {
    world::SceneEditSet SceneEditsBefore;
    std::vector<EntityBefore> Entities;  // first touch order
    std::map<std::string, nlohmann::json, std::less<>> TuningBefore;  // domain -> snapshot (null: no snapshot)
    std::optional<nlohmann::json> MaterialsBefore;
    // Physical path -> file content before the turn (nullopt: the file did not exist).
    std::map<std::string, std::optional<std::string>, std::less<>> PrefabFilesBefore;
    bool SceneReplaced = false;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Entities.empty() && TuningBefore.empty() && !MaterialsBefore.has_value() && PrefabFilesBefore.empty() &&
            !SceneReplaced;
    }
};

[[nodiscard]] nlohmann::json ReadComponent(
    const world::World& SourceWorld,
    world::EntityId Entity,
    std::string_view Component
) {
    const world::IComponentPool* Pool = SourceWorld.FindPoolByName(Component);
    nlohmann::json Value;
    if (Pool == nullptr || !Pool->Contains(Entity) ||
        !Pool->SerializeEntityJson(Entity, Value, core::FieldFlags::LiveTunable)) {
        return nlohmann::json{};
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
bool RestoreFile(const std::string& Path, const std::optional<std::string>& Before) {
    const std::filesystem::path Physical = platform::Utf8ToPath(Path);
    if (Before.has_value()) {
        return platform::WriteFileAtomic(
            Physical,
            std::span<const u8>(reinterpret_cast<const u8*>(Before->data()), Before->size())
        );
    }
    std::error_code Error;
    std::filesystem::remove(Physical, Error);
    return !std::filesystem::exists(Physical, Error);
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
    const nlohmann::json Value = ReadComponent(SourceWorld, Entity, Component);
    if (Inserted) {
        Before.Existed = !Value.is_null();
    }
    if (!Before.Existed || !Before.Removed.is_null()) {
        return;  // undo removes it, or puts the whole removed component back
    }
    // A component's serialized fields: only the ones this change touches are kept.
    core::JsonObjectReader Reader(Value, std::string(Component), core::JsonObjectReader::UnknownKeys::Allow);
    for (const std::string& Field : Fields) {
        if (Reader.Has(Field) && !Before.Fields.contains(Field)) {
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
    const nlohmann::json Value = ReadComponent(SourceWorld, Entity, Component);
    if (Inserted) {
        Before.Existed = !Value.is_null();
    }
    if (Before.Existed && Before.Removed.is_null() && !Value.is_null()) {
        Before.Removed = Value;  // field changes recorded earlier this turn still apply on top
    }
}

void AgentUndoJournal::BeforeNameAndTag(const world::World& SourceWorld, world::EntityId Entity) {
    EntityBefore* Record = Impl->Touch(SourceWorld, Entity);
    if (Record == nullptr || !Record->Existed || Record->NameAndTag.has_value()) {
        return;
    }
    const auto* Name = SourceWorld.TryGet<world::NameComponent>(Entity);
    Record->NameAndTag =
        std::make_pair(Name != nullptr ? Name->Name : std::string(), Name != nullptr ? Name->Tag : std::string());
}

void AgentUndoJournal::BeforeEntityDestroyed(const world::World& SourceWorld, world::EntityId Entity) {
    EntityBefore* Record = Impl->Touch(SourceWorld, Entity);
    if (Record == nullptr || !Record->Existed || !Record->Destroyed.is_null()) {
        return;
    }
    nlohmann::json Whole = SourceWorld.SerializeEntity(Entity, core::FieldFlags::Serializable);
    const nlohmann::json Live = SourceWorld.SerializeEntity(Entity, core::FieldFlags::LiveTunable);
    core::JsonObjectReader LiveReader(Live, "entity", core::JsonObjectReader::UnknownKeys::Allow);
    nlohmann::json LiveComponents = nlohmann::json::object();
    LiveReader.ReadRaw("components", LiveComponents);
    if (LiveComponents.is_object()) {
        for (const auto& [Component, Values] : LiveComponents.items()) {
            if (!Whole["components"].contains(Component)) {
                continue;  // runtime-only components come back from their systems
            }
            Whole["components"][Component].update(Values);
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
        Entry->SnapshotFunction ? Entry->SnapshotFunction() : nlohmann::json{}
    );
}

void AgentUndoJournal::BeforeMaterialChange(const runtime::Runtime& SourceRuntime) {
    if (Impl->Current.has_value() && !Impl->Current->MaterialsBefore.has_value()) {
        Impl->Current->MaterialsBefore = SourceRuntime.CaptureMaterialOverrides();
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

    std::string Error;
    if (!TargetWorld.IsAlive(Entity)) {
        if (Before.Destroyed.is_null()) {
            Result.Problems.push_back(
                std::format("Entity {} is gone (the game removed it), so its changes stay undone", Before.Id.ToString())
            );
            return;
        }
        core::JsonObjectReader DestroyedReader(Before.Destroyed, "entity", core::JsonObjectReader::UnknownKeys::Allow);
        std::string Name;
        std::string Tag;
        nlohmann::json Components;
        DestroyedReader.Read("name", Name);
        DestroyedReader.Read("tag", Tag);
        DestroyedReader.ReadRaw("components", Components);
        Entity = TargetWorld.SpawnWithUuid(Name, Before.Id);
        if (!Entity.IsValid()) {
            Result.Problems.push_back(
                std::format("Entity {} cannot come back: another entity has its uuid now", Before.Id.ToString())
            );
            return;
        }
        auto& NameEntry = TargetWorld.AddOrReplace<world::NameComponent>(Entity);
        NameEntry.Name = Name;
        NameEntry.Tag = std::move(Tag);
        if (!Components.is_null() && !TargetWorld.ApplyEntityComponentsJson(Entity, Components, Error)) {
            Result.Problems.push_back(std::format("Entity {} came back incomplete: {}", Name, Error));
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
                if (!TargetWorld.RemoveEntityComponentsByName(Entity, Names, Error)) {
                    Result.Problems.push_back(
                        std::format("Could not remove {} from entity {}: {}", Component, Before.Id.ToString(), Error)
                    );
                }
            }
            continue;
        }
        nlohmann::json Patch = Values.Removed.is_null() ? nlohmann::json::object() : Values.Removed;
        if (!Pool->Contains(Entity) && Patch.empty()) {
            Result.Problems.push_back(std::format("{} of entity {} is gone", Component, Before.Id.ToString()));
            continue;
        }
        Patch.update(Values.Fields);
        if (!Patch.empty() &&
            !TargetWorld.ApplyEntityComponentsJson(Entity, nlohmann::json{{Component, std::move(Patch)}}, Error)) {
            Result.Problems.push_back(std::format("{} of entity {}: {}", Component, Before.Id.ToString(), Error));
        }
    }

    if (Before.Components.contains("Transform")) {
        TargetRuntime.FollowEditedTransform(Entity);
    }

    if (Before.NameAndTag.has_value()) {
        auto& NameEntry = TargetWorld.AddOrReplace<world::NameComponent>(Entity);
        NameEntry.Name = Before.NameAndTag->first;
        NameEntry.Tag = Before.NameAndTag->second;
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
        if (Before.Existed && !Before.Destroyed.is_null() && TargetWorld.IsAlive(Replacement)) {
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
        const world::TuningDomainEntry* Entry = TargetRuntime.GetTuningDomainRegistry().Find(Domain);
        std::string Error;
        if (Snapshot.is_null() || Entry == nullptr || !Entry->LoadFromJsonFunction) {
            Result.Problems.push_back(
                std::format("Tuning '{}' cannot be undone here; reload its file to reset it", Domain)
            );
        } else if (!Entry->LoadFromJsonFunction(Snapshot, Error)) {
            Result.Problems.push_back(std::format("Tuning '{}': {}", Domain, Error));
        } else {
            Result.TuningDomainsRestored.push_back(Domain);
        }
    }

    if (Turn.MaterialsBefore.has_value()) {
        std::string Error;
        Result.MaterialsRestored = TargetRuntime.RestoreMaterialOverrides(*Turn.MaterialsBefore, Error);
        if (!Result.MaterialsRestored) {
            Result.Problems.push_back(std::format("Materials: {}", Error));
        }
    }

    for (const auto& [Path, Before] : Turn.PrefabFilesBefore) {
        if (RestoreFile(Path, Before)) {
            ++Result.PrefabFilesRestored;
        } else {
            Result.Problems.push_back(std::format("Prefab file '{}' could not be put back", Path));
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
