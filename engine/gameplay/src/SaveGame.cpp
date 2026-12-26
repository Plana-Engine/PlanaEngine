#include "plana/gameplay/SaveGame.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/SchemaUpgrade.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

constexpr std::array<core::SchemaUpgradeStep, 0> SaveUpgradeSteps{};

constexpr usize MaxSlotNameLength = 64;

[[nodiscard]] bool IsSlotNameCharacter(char Character) noexcept {
    return core::IsAsciiLower(Character) || core::IsAsciiDigit(Character) || Character == '_' || Character == '-';
}

[[nodiscard]] std::vector<world::EntityId> CollectSavedEntities(const world::World& Source, SaveScope Scope) {
    std::set<std::pair<std::string, world::EntityId>> Ordered;
    switch (Scope) {
        case SaveScope::Game:
            Source.Each<SavedComponent>([&](world::EntityId Marked, const SavedComponent&) {
                for (const world::EntityId Entity : Source.CollectWithDescendants(Marked)) {
                    Ordered.emplace(Source.GetUuid(Entity).ToString(), Entity);
                }
            });
            break;
        case SaveScope::FastRestart:
            for (const world::EntityId Entity : Source.GetAliveEntitiesSorted()) {
                Ordered.emplace(Source.GetUuid(Entity).ToString(), Entity);
            }
            break;
    }
    std::vector<world::EntityId> Entities;
    Entities.reserve(Ordered.size());
    for (const auto& [UuidText, Entity] : Ordered) {
        Entities.push_back(Entity);
    }
    return Entities;
}

[[nodiscard]] core::FieldFilter GetSaveFieldFilter(SaveScope Scope) noexcept {
    switch (Scope) {
        case SaveScope::Game:
            return core::FieldFilter::Saved;
        case SaveScope::FastRestart:
            return core::FieldFilter::All;
    }
    return core::FieldFilter::Saved;
}

template <typename CheckType>
void DropUntakenFields(
    const core::TypeDescriptor& Descriptor,
    core::Json& Fields,
    const CheckType& Check,
    std::set<std::string>& Dropped
) {
    if (!Fields.IsObject()) {
        Dropped.insert(std::format("{}: not an object of fields", Descriptor.Name));
        Fields = core::Json::MakeObject();
        return;
    }
    if (Check(Fields)) {
        return;
    }
    std::vector<std::string> Untaken;
    for (const auto& [Key, Value] : Fields.Members()) {
        if (Descriptor.FindField(Key) == nullptr) {
            Dropped.insert(std::format("{}.{}: no such field in this build", Descriptor.Name, Key));
            Untaken.push_back(Key);
            continue;
        }
        core::Json Single = core::Json::MakeObject();
        Single[Key] = Value;
        if (const core::Result<void> Taken = Check(Single); !Taken) {
            Dropped.insert(std::format("{}.{}: {}", Descriptor.Name, Key, Taken.error().Message));
            Untaken.push_back(Key);
        }
    }
    for (const std::string& Key : Untaken) {
        Fields.Erase(Key);
    }
}

void DropMissingGameState(core::Json& Root, const world::World& Target, std::set<std::string>& Dropped) {
    const std::string* const Name = std::as_const(Root)["game_state"].AsString();
    if (Name == nullptr) {
        return;
    }
    const auto* const State = Target.TryGetResource<GameStateResource>();
    if (State == nullptr || !State->Has(core::StringId::FromText(*Name))) {
        Dropped.insert(
            std::format("game state '{}': not a state of this game; the game starts in its initial state", *Name)
        );
        Root.Erase("game_state");
        Root.Erase("game_pause");
    }
}

void DropMissingPause(core::Json& Root, const world::World& Target, std::set<std::string>& Dropped) {
    const std::string* const Name = std::as_const(Root)["game_pause"].AsString();
    if (Name == nullptr) {
        return;
    }
    const auto* const State = Target.TryGetResource<GameStateResource>();
    if (State == nullptr || !State->HasPause(core::StringId::FromText(*Name))) {
        Dropped.insert(std::format("game pause '{}': not a pause of this game; the game starts unpaused", *Name));
        Root.Erase("game_pause");
    }
}

void DropUnknownResources(core::Json& Resources, const world::World& Target, std::set<std::string>& Dropped) {
    std::vector<std::string> Unknown;
    const auto Slots = Target.GetGameResources();
    for (const auto& [Name, Fields] : Resources.Members()) {
        const auto Slot = std::ranges::find(Slots, std::string_view(Name), [](const world::GameResourceSlot& Each) {
            return std::string_view(Each.Descriptor->Name);
        });
        if (Slot == Slots.end()) {
            Dropped.insert(std::format("{}: no such game resource in this build", Name));
            Unknown.push_back(Name);
            continue;
        }
        DropUntakenFields(
            *Slot->Descriptor,
            *Resources.Find(Name),
            [&Slot](const core::Json& Checked) -> core::Result<void> {
                core::Result<world::GameResourceSetter> Read = Slot->Read(Checked, core::FieldFilter::All);
                if (!Read) {
                    return core::Fail(std::move(Read).error());
                }
                return {};
            },
            Dropped
        );
    }
    for (const std::string& Name : Unknown) {
        Resources.Erase(Name);
    }
}

void DropUnknownComponents(core::Json& Components, const world::World& Target, std::set<std::string>& Dropped) {
    std::vector<std::string> Unknown;
    for (const auto& [Name, Fields] : Components.Members()) {
        const world::IComponentPool* const Pool = Target.FindPoolByName(Name);
        if (Pool == nullptr) {
            Dropped.insert(std::format("{}: no such component in this build", Name));
            Unknown.push_back(Name);
            continue;
        }
        DropUntakenFields(
            Pool->GetTypeDescriptor(),
            *Components.Find(Name),
            [Pool](const core::Json& Checked) {
                return Pool->ValidatePatchJson(world::EntityId{}, Checked, core::FieldFilter::All);
            },
            Dropped
        );
    }
    for (const std::string& Name : Unknown) {
        Components.Erase(Name);
    }
}

// What is not an object stays as it is; reading the save then says so.
[[nodiscard]] std::vector<std::string> DropWhatTargetLacks(core::Json& Root, const world::World& Target) {
    std::set<std::string> Dropped;
    DropMissingGameState(Root, Target, Dropped);
    DropMissingPause(Root, Target, Dropped);
    if (core::Json* const Resources = Root.Find("game_resources"); Resources != nullptr && Resources->IsObject()) {
        DropUnknownResources(*Resources, Target, Dropped);
    }
    if (core::Json* const Entities = Root.Find("entities")) {
        for (core::Json& Entry : Entities->Elements()) {
            core::Json* const Components = Entry.Find("components");
            if (Components != nullptr && Components->IsObject()) {
                DropUnknownComponents(*Components, Target, Dropped);
            }
        }
    }
    return {Dropped.begin(), Dropped.end()};
}

[[nodiscard]] bool SavesEngineState(const world::IComponentPool& Pool, SaveScope Scope) {
    return Pool.HasWriteOwner() && (Scope == SaveScope::FastRestart || Pool.GetTypeDescriptor().SavedInGame);
}

// Engine state: what only systems write, which is put back apart from the rest.
[[nodiscard]] core::Result<void> SplitEngineState(
    const core::Json& Components,
    const world::World& Target,
    SaveScope Scope,
    SaveGameContents::Entity& OutEntry
) {
    for (const auto& [Name, Fields] : Components.Members()) {
        const world::IComponentPool* const Pool = Target.FindPoolByName(Name);
        if (Pool == nullptr || !SavesEngineState(*Pool, Scope)) {
            OutEntry.Components[Name] = Fields;
            continue;
        }
        if (core::Result<void> Checked = Pool->ValidatePatchJson(world::EntityId{}, Fields, core::FieldFilter::All);
            !Checked) {
            return Checked;
        }
        OutEntry.EngineState[Name] = Fields;
    }
    return {};
}

[[nodiscard]] core::Result<core::Uuid> ReadUuid(std::string_view Path, std::string_view Text) {
    const std::optional<core::Uuid> Id = core::Uuid::Parse(Text);
    if (!Id.has_value() || !Id->IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: '{}' is not a Uuid", Path, Text));
    }
    return *Id;
}

[[nodiscard]] core::Result<void> ReadSavedEntities(
    const core::Json& EntitiesJson,
    const world::World& Target,
    SaveGameContents& Contents
) {
    const core::FieldFilter Filter = GetSaveFieldFilter(Contents.Scope);
    world::World Staging(Target.GetDeterministicSeed());
    Target.CloneRegisteredComponentsTo(Staging);
    Staging.SetPrefabs(Target.GetPrefabs());
    for (usize Index = 0; Index < EntitiesJson.Size(); ++Index) {
        const std::string Path = std::format("save.entities[{}]", Index);
        const core::Json& EntryJson = *EntitiesJson.Element(Index);
        std::string UuidText;
        SaveGameContents::Entity Entry;
        Entry.Components = core::Json::MakeObject();
        Entry.EngineState = core::Json::MakeObject();
        core::JsonObjectReader Reader(EntryJson, Path);
        Reader.ReadRequired("uuid", UuidText);
        Reader.Read("name", Entry.Name);
        const core::Json* const Components = Reader.Find("components");
        Reader.Read("spawned_at_runtime", Entry.SpawnedAtRuntime);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        core::Result<core::Uuid> Id = ReadUuid(Path + ".uuid", UuidText);
        if (!Id) {
            return core::Fail(std::move(Id).error());
        }
        Entry.Id = *Id;
        if (Components != nullptr && Components->IsObject()) {
            if (core::Result<void> Split = SplitEngineState(*Components, Target, Contents.Scope, Entry); !Split) {
                return core::Fail(std::move(Split).error().WithContext(Path));
            }
        } else if (Components != nullptr) {
            Entry.Components = *Components;
        }
        const world::EntityId Staged = Staging.SpawnWithUuid(Entry.Name, Entry.Id);
        if (!Staged.IsValid()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: Uuid {} is saved twice", Path, UuidText));
        }
        if (core::Result<void> Applied = Staging.ApplyEntityComponentsJson(Staged, Entry.Components, Filter);
            !Applied) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: {}", Path, Applied.error().Message));
        }
        Contents.Entities.push_back(std::move(Entry));
    }
    if (const std::string RuleErrors = Staging.FindAllComponentRuleErrors(); !RuleErrors.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save.entities break component rules:\n{}", RuleErrors)
        );
    }

    return {};
}

[[nodiscard]] core::Result<void> ReadSavedPlayers(const core::Json& PlayersJson, SaveGameContents& Contents) {
    std::set<u32> Slots;
    std::set<core::PersonId> Persons;
    for (usize Index = 0; Index < PlayersJson.Size(); ++Index) {
        const std::string Path = std::format("save.players[{}]", Index);
        SaveGameContents::Player Player;
        std::string PersonText;
        std::string ControlledText;
        core::JsonObjectReader Reader(*PlayersJson.Element(Index), Path);
        Reader.Read("person", PersonText);
        Reader.Read("slot", Player.Slot);
        Reader.ReadRequired("controlled", ControlledText);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (PersonText.empty() && !Player.Slot) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: needs a person or a slot", Path));
        }
        if (Player.Slot && (*Player.Slot >= MaxPlayerSlots || !Slots.insert(*Player.Slot).second)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.slot: {} is not a free slot below {}", Path, *Player.Slot, MaxPlayerSlots)
            );
        }
        if (!PersonText.empty()) {
            const std::optional<core::PersonId> Person = core::PersonId::Parse(PersonText);
            if (!Person) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("{}.person: '{}' is not a person's Uuid", Path, PersonText)
                );
            }
            if (!Persons.insert(*Person).second) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("{}.person: {} is saved twice", Path, PersonText)
                );
            }
            Player.Person = *Person;
        }
        core::Result<core::Uuid> Controlled = ReadUuid(Path + ".controlled", ControlledText);
        if (!Controlled) {
            return core::Fail(std::move(Controlled).error());
        }
        const bool IsSaved = std::ranges::any_of(Contents.Entities, [&](const SaveGameContents::Entity& Entry) {
            return Entry.Id == *Controlled;
        });
        if (!IsSaved) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.controlled: {} is not a saved entity", Path, ControlledText)
            );
        }
        Player.Controlled = *Controlled;
        Contents.Players.push_back(Player);
    }
    return {};
}

// A Fast Restart also carries a new scene that has no file yet.
[[nodiscard]] bool MayLackScene(SaveScope Scope, std::string_view Scene) {
    return Scope == SaveScope::FastRestart && Scene.empty();
}

[[nodiscard]] core::Result<core::Json> WriteSave(const world::World& Source, std::string_view Scene, SaveScope Scope) {
    if (core::Result<void> Checked = core::CheckAssetPathForm(core::AssetPathKind::Scene, Scene);
        !Checked && !MayLackScene(Scope, Scene)) {
        return core::Fail(std::move(Checked).error().WithContext(std::format("save: scene '{}'", Scene)));
    }
    const core::FieldFilter Filter = GetSaveFieldFilter(Scope);
    core::Json Root{
        {"schema_version", GetSaveSchemaVersion()},
        {"scene", std::string(Scene)},
        {"game_resources", Source.SerializeGameResources(Filter)},
    };
    if (const auto* const State = Source.TryGetResource<GameStateResource>();
        State != nullptr && !State->Current.IsEmpty()) {
        Root["game_state"] = std::string(State->Current.GetText());
        if (Scope == SaveScope::FastRestart && State->IsPaused()) {
            Root["game_pause"] = std::string(State->Pause.GetText());
        }
    }

    const std::vector<world::EntityId> SavedEntities = CollectSavedEntities(Source, Scope);
    const std::set<world::EntityId> SavedSet(SavedEntities.begin(), SavedEntities.end());
    core::Json Entities = core::Json::MakeArray();
    for (const world::EntityId Entity : SavedEntities) {
        core::Json Entry = Source.SerializeEntity(Entity, Filter);
        for (const world::IComponentPool* const Pool : Source.GetEntityComponentPools(Entity)) {
            if (Pool->GetTypeDescriptor().SavedInGame) {
                Entry["components"][Pool->GetTypeDescriptor().Name] =
                    Pool->SerializeEntityJson(Entity, core::FieldFilter::All).value_or(core::Json::MakeObject());
            }
        }
        if (Source.IsSpawnedAtRuntime(Entity)) {
            Entry["spawned_at_runtime"] = true;
        }
        Entities.PushBack(std::move(Entry));
    }
    core::Json Players = core::Json::MakeArray();
    Source.Each<PlayerComponent>([&](world::EntityId, const PlayerComponent& Player) {
        const world::EntityId Controlled = Source.Resolve(Player.Controlled);
        if (Controlled.IsValid() && SavedSet.contains(Controlled)) {
            core::Json Entry{{"controlled", Source.GetUuid(Controlled).ToString()}};
            if (Player.Person.IsValid()) {
                Entry["person"] = Player.Person.ToString();
            }
            if (Player.Slot) {
                Entry["slot"] = *Player.Slot;
            }
            Players.PushBack(std::move(Entry));
        }
    });
    if (!Entities.IsEmpty()) {
        Root["entities"] = std::move(Entities);
        Root["uuid_counter"] = Source.GetUuidCounter();
    }
    if (!Players.IsEmpty()) {
        Root["players"] = std::move(Players);
    }
    return Root;
}

}  // namespace

const core::TypeDescriptor& SavedComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SavedComponent>("Save files keep this entity and its children").Build();
    return Descriptor;
}

const core::TypeDescriptor& SaveGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SaveGameRequest>("Writes the game into a save slot once the tick ends")
            .Field("Slot", &SaveGameRequest::Slot)
            .Describe("Save slot name (a-z, 0-9, '_', '-'): the file save://<slot>.save.json")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LoadGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LoadGameRequest>("Loads a save slot once the tick ends")
            .Field("Slot", &LoadGameRequest::Slot)
            .Describe("Save slot name (a-z, 0-9, '_', '-'): the file save://<slot>.save.json")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& DeleteSaveRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DeleteSaveRequest>("Deletes a save slot once the tick ends")
            .Field("Slot", &DeleteSaveRequest::Slot)
            .Describe("Save slot name (a-z, 0-9, '_', '-'): the file save://<slot>.save.json")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SaveSlotResultMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SaveSlotResultMessage>("A save slot was saved, loaded or deleted, or could not be")
            .Field("Slot", &SaveSlotResultMessage::Slot)
            .Describe("The slot the request named")
            .Field("Operation", &SaveSlotResultMessage::Operation)
            .Describe("What the request asked for")
            .Field("Error", &SaveSlotResultMessage::Error)
            .Describe("Why it failed; empty when it worked")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SaveSlotItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SaveSlotItem>("A save file the player has")
            .Field("Slot", &SaveSlotItem::Slot)
            .Describe("Save slot name")
            .Field("WrittenUnixSec", &SaveSlotItem::WrittenUnixSec)
            .Describe("When the file was written: seconds since 1970-01-01 UTC")
            .Build();
    return Descriptor;
}

const SaveSlotItem* SaveSlotsResource::Find(core::StringId Slot) const {
    const auto Found = std::ranges::find(Slots, Slot, &SaveSlotItem::Slot);
    return Found == Slots.end() ? nullptr : &*Found;
}

const core::TypeDescriptor& SaveSlotsUpdateRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SaveSlotsUpdateRequest>(
            "Sent by the runtime alone: the save files there are now, and how a save, load or delete went"
        )
            .Field("Slots", &SaveSlotsUpdateRequest::Slots)
            .Describe("Every save file")
            .Field("AnsweredSlot", &SaveSlotsUpdateRequest::AnsweredSlot)
            .Describe("The slot a request named; empty when only the list changed")
            .Field("Operation", &SaveSlotsUpdateRequest::Operation)
            .Describe("What that request asked for")
            .Field("Error", &SaveSlotsUpdateRequest::Error)
            .Describe("Why it failed; empty when it worked")
            .Build();
    return Descriptor;
}

std::span<const core::SchemaUpgradeStep> GetSaveUpgradeSteps() noexcept {
    return SaveUpgradeSteps;
}

i32 GetSaveSchemaVersion() noexcept {
    return core::CurrentSchemaVersion(SaveUpgradeSteps);
}

core::Result<std::string> GetSaveSlotPath(core::StringId Slot) {
    const std::string_view Name = Slot.GetText();
    if (Name.empty() || Name.size() > MaxSlotNameLength || !std::ranges::all_of(Name, IsSlotNameCharacter)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save slot '{}': expected 1 to {} of a-z, 0-9, '_' and '-'", Name, MaxSlotNameLength)
        );
    }
    return std::format("save://{}{}", Name, SaveSlotFileSuffix);
}

core::StringId FindSlotOfSaveFile(std::string_view Path) {
    if (!Path.ends_with(SaveSlotFileSuffix)) {
        return {};
    }
    Path.remove_suffix(SaveSlotFileSuffix.size());
    const core::StringId Slot = core::StringId::FromText(Path.substr(Path.rfind('/') + 1));
    return GetSaveSlotPath(Slot) ? Slot : core::StringId{};
}

core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene) {
    return WriteSave(Source, Scene, SaveScope::Game);
}

core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene, const FastRestartRun& Run) {
    core::Result<core::Json> Root = WriteSave(Source, Scene, SaveScope::FastRestart);
    if (Root) {
        (*Root)["scope"] = std::string(core::EnumName(SaveScope::FastRestart));
        (*Root)["tick"] = Run.Tick;
        (*Root)["random_seed"] = Run.RandomSeed;
        (*Root)["paused"] = Run.Paused;
        (*Root)["played"] = Run.Played;
        (*Root)["new_scene_name"] = Run.NewSceneName;
        (*Root)["scene_edits"] = Run.SceneEdits;
        (*Root)["play_start_scene"] = Run.PlayStartScene;
        (*Root)["play_start_tick"] = Run.PlayStartTick;
        (*Root)["play_start_scene_edits"] = Run.PlayStartSceneEdits;
        (*Root)["unsaved_tuning"] = Run.UnsavedTuning;
        (*Root)["unsaved_particle_effects"] = Run.UnsavedParticleEffects;
        (*Root)["unsaved_materials"] = Run.UnsavedMaterials;
    }
    return Root;
}

core::Result<SaveGameContents> SaveGameFromJson(
    core::Json Root,
    const world::World& Target,
    SaveScope Scope,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
) {
    if (core::Result<void> Upgraded = core::UpgradeSchemaVersion(Root, UpgradeSteps); !Upgraded) {
        return core::Fail(std::move(Upgraded).error().WithContext("save"));
    }
    const bool FastRestartFile = Root.StringOr("scope") == core::EnumName(SaveScope::FastRestart);
    if (FastRestartFile != (Scope == SaveScope::FastRestart)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save.scope: expected a {} file", core::EnumName(Scope))
        );
    }
    SaveGameContents Contents;
    Contents.Scope = Scope;
    if (Scope == SaveScope::FastRestart) {
        Contents.Dropped = DropWhatTargetLacks(Root, Target);
    }
    i32 Version = 0;
    std::string Scene;
    std::string StateName;
    std::string PauseName;
    std::string ScopeText;
    core::JsonObjectReader Reader(Root, "save");
    Reader.Read("schema_version", Version);
    Reader.ReadRequired("scene", Scene);
    Reader.Read("game_state", StateName);
    const core::Json* const Resources = Reader.Find("game_resources");
    const core::Json* const Entities = Reader.Find("entities");
    const core::Json* const Players = Reader.Find("players");
    Reader.Read("uuid_counter", Contents.UuidCounter);
    if (Scope == SaveScope::FastRestart) {
        Contents.Run.SceneEdits = core::Json::MakeObject();
        Contents.Run.PlayStartSceneEdits = core::Json::MakeObject();
        Contents.Run.UnsavedTuning = core::Json::MakeObject();
        Contents.Run.UnsavedParticleEffects = core::Json::MakeObject();
        Contents.Run.UnsavedMaterials = core::Json::MakeObject();
        Reader.Read("scope", ScopeText);
        Reader.Read("game_pause", PauseName);
        Reader.Read("tick", Contents.Run.Tick);
        Reader.Read("random_seed", Contents.Run.RandomSeed);
        Reader.Read("paused", Contents.Run.Paused);
        Reader.Read("played", Contents.Run.Played);
        Reader.Read("new_scene_name", Contents.Run.NewSceneName);
        Reader.Read("scene_edits", Contents.Run.SceneEdits);
        Reader.Read("play_start_scene", Contents.Run.PlayStartScene);
        Reader.Read("play_start_tick", Contents.Run.PlayStartTick);
        Reader.Read("play_start_scene_edits", Contents.Run.PlayStartSceneEdits);
        Reader.Read("unsaved_tuning", Contents.Run.UnsavedTuning);
        Reader.Read("unsaved_particle_effects", Contents.Run.UnsavedParticleEffects);
        Reader.Read("unsaved_materials", Contents.Run.UnsavedMaterials);
    }
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    if ((Entities != nullptr && !Entities->IsArray()) || (Players != nullptr && !Players->IsArray())) {
        return core::Fail(core::ErrorCode::InvalidData, "save.entities and save.players: expected arrays");
    }
    core::Result<core::ScenePath> ScenePath = core::FieldCodec<core::ScenePath>::FromJson(core::Json(Scene));
    if (!ScenePath || (!ScenePath->IsSet() && !MayLackScene(Scope, Scene))) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save.scene '{}': {}", Scene, ScenePath ? "is empty" : ScenePath.error().Message)
        );
    }
    Contents.Scene = *std::move(ScenePath);
    Contents.GamePause = core::StringId::FromText(PauseName);
    if (!StateName.empty()) {
        Contents.GameState = core::StringId::FromText(StateName);
        const auto* const State = Target.TryGetResource<GameStateResource>();
        if (State == nullptr || !State->Has(Contents.GameState)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("save.game_state: '{}' is not a state of this game", StateName)
            );
        }
    }
    const core::Json NoResources = core::Json::MakeObject();
    core::Result<std::vector<world::GameResourceSetter>> Setters =
        Target.ReadGameResources(Resources != nullptr ? *Resources : NoResources, GetSaveFieldFilter(Scope));
    if (!Setters) {
        return core::Fail(std::move(Setters).error().WithContext("save"));
    }
    Contents.GameResources = *std::move(Setters);
    if (Entities != nullptr) {
        if (core::Result<void> Read = ReadSavedEntities(*Entities, Target, Contents); !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    if (Players != nullptr) {
        if (core::Result<void> Read = ReadSavedPlayers(*Players, Contents); !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    return Contents;
}

core::Result<SaveGameContents> SaveGameFromJson(core::Json Root, const world::World& Target, SaveScope Scope) {
    return SaveGameFromJson(std::move(Root), Target, Scope, GetSaveUpgradeSteps());
}

void RegisterSaveGameTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<SavedComponent>();
    TargetWorld.RegisterRequest<SaveGameRequest>();
    TargetWorld.RegisterRequest<LoadGameRequest>();
    TargetWorld.RegisterRequest<DeleteSaveRequest>();
    TargetWorld.RegisterRequest<SaveSlotsUpdateRequest>();
    TargetWorld.RegisterMessage<SaveSlotResultMessage>();
    TargetWorld.SetResource(SaveSlotsResource{});
}

namespace {

using SaveSlotsWorld = world::SystemWorld<
    world::Reads<>,
    world::Writes<SaveSlotsResource, SaveSlotResultMessage>,
    world::Sends<>,
    world::Takes<SaveSlotsUpdateRequest>>;

void UpdateSaveSlots(SaveSlotsWorld& World) {
    for (SaveSlotsUpdateRequest& Update : World.TakeRequests<SaveSlotsUpdateRequest>()) {
        World.GetResource<SaveSlotsResource>().Slots = std::move(Update.Slots);
        if (!Update.AnsweredSlot.IsEmpty()) {
            World.WriteMessage(
                SaveSlotResultMessage{
                    .Slot = Update.AnsweredSlot,
                    .Operation = Update.Operation,
                    .Error = std::move(Update.Error),
                }
            );
        }
    }
}

}  // namespace

core::Result<void> AddSaveGameSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.update_save_slots",
             .Stage = world::SystemStage::Input,
             .InPause = world::WhilePaused::RunsInGamePause},
            &UpdateSaveSlots
        )
    );
}

}  // namespace plana::gameplay
