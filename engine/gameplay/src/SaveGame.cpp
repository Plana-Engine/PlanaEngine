#include "plana/gameplay/SaveGame.h"

#include <algorithm>
#include <array>
#include <format>
#include <set>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/SchemaUpgrade.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

// One step per change of the save format (core/SchemaUpgrade.h): step i turns version i+1 into i+2. Never edit or
// remove a step; players keep files of every version.
constexpr std::array<core::SchemaUpgradeStep, 0> SaveUpgradeSteps{};

constexpr usize MaxSlotNameLength = 64;

[[nodiscard]] bool IsSlotNameCharacter(char Character) noexcept {
    return (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9') || Character == '_' ||
        Character == '-';
}

// The entities a save of Scope holds, ordered by Uuid so the same world saves the same text. Game: every entity marked
// SavedComponent and every child of one. FastRestart: every entity.
[[nodiscard]] std::vector<world::EntityId> CollectSavedEntities(const world::World& Source, SaveScope Scope) {
    std::set<std::pair<std::string, world::EntityId>> Ordered;
    switch (Scope) {
        case SaveScope::Game:
            Source.Each<SavedComponent>([&](world::EntityId Marked, const SavedComponent& /*Marker*/) {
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

// The fields a save of Scope writes and reads: a player's save only the saved ones, a Fast Restart every one.
[[nodiscard]] core::FieldFilter GetSaveFieldFilter(SaveScope Scope) noexcept {
    switch (Scope) {
        case SaveScope::Game:
            return core::FieldFilter::Saved;
        case SaveScope::FastRestart:
            return core::FieldFilter::All;
    }
    return core::FieldFilter::Saved;
}

// Fields (an object of field keys) Descriptor's type takes, one at a time: Check says whether a field takes its value.
// The others go, each listed in Dropped as "<Type>.<field>: why".
template <typename CheckType>
[[nodiscard]] core::Json KeepTakenFields(
    const core::TypeDescriptor& Descriptor,
    const core::Json& Fields,
    const CheckType& Check,
    std::set<std::string>& Dropped
) {
    core::Json Kept = core::Json::MakeObject();
    if (!Fields.IsObject()) {
        Dropped.insert(std::format("{}: not an object of fields", Descriptor.Name));
        return Kept;
    }
    for (const auto& [Key, Value] : Fields.Members()) {
        if (Descriptor.FindField(Key) == nullptr) {
            Dropped.insert(std::format("{}.{}: no such field in this build", Descriptor.Name, Key));
            continue;
        }
        core::Json Single = core::Json::MakeObject();
        Single[Key] = Value;
        if (const core::Result<void> Taken = Check(Single); !Taken) {
            Dropped.insert(std::format("{}.{}: {}", Descriptor.Name, Key, Taken.error().Message));
            continue;
        }
        Kept[Key] = Value;
    }
    return Kept;
}

// A Fast Restart file may come from a build before the one reading it: leaves out of Root what Target no longer has
// (a game state, game resource or component it does not register, a field its type lacks, a value the field's type
// refuses) and lists each in the returned lines. What is left reads strictly like any save. Nothing renames: a renamed
// field is listed as dropped and keeps its default.
[[nodiscard]] std::vector<std::string> DropWhatTargetLacks(core::Json& Root, const world::World& Target) {
    std::set<std::string> Dropped;
    if (const core::Json* const StateJson = Root.Find("game_state"); StateJson != nullptr) {
        const std::string* const StateName = StateJson->AsString();
        const auto* const State = Target.TryGetResource<GameStateResource>();
        if (StateName != nullptr && (State == nullptr || !State->Has(core::StringId::FromText(*StateName)))) {
            Dropped.insert(
                std::format(
                    "game state '{}': not a state of this game; the game starts in its initial state",
                    *StateName
                )
            );
            (void)Root.Erase("game_state");
        }
    }
    if (const core::Json* const Resources = Root.Find("game_resources");
        Resources != nullptr && Resources->IsObject()) {
        core::Json Kept = core::Json::MakeObject();
        for (const auto& [Name, Fields] : Resources->Members()) {
            const auto Slots = Target.GetGameResources();
            const auto Slot = std::ranges::find(Slots, std::string_view(Name), [](const world::GameResourceSlot& Each) {
                return std::string_view(Each.Descriptor->Name);
            });
            if (Slot == Slots.end()) {
                Dropped.insert(std::format("{}: no such game resource in this build", Name));
                continue;
            }
            Kept[Name] = KeepTakenFields(
                *Slot->Descriptor,
                Fields,
                [&Slot](const core::Json& Single) -> core::Result<void> {
                    core::Result<world::GameResourceSetter> Read = Slot->Read(Single, core::FieldFilter::All);
                    if (!Read) {
                        return core::Fail(std::move(Read).error());
                    }
                    return {};
                },
                Dropped
            );
        }
        Root["game_resources"] = std::move(Kept);
    }
    if (core::Json* const Entities = Root.Find("entities"); Entities != nullptr && Entities->IsArray()) {
        for (core::Json& Entry : Entities->Elements()) {
            const core::Json* const Components = Entry.IsObject() ? Entry.Find("components") : nullptr;
            if (Components == nullptr || !Components->IsObject()) {
                continue;  // the strict read reports it
            }
            core::Json Kept = core::Json::MakeObject();
            for (const auto& [Name, Fields] : Components->Members()) {
                const world::IComponentPool* const Pool = Target.FindPoolByName(Name);
                if (Pool == nullptr) {
                    Dropped.insert(std::format("{}: no such component in this build", Name));
                    continue;
                }
                Kept[Name] = KeepTakenFields(
                    Pool->GetTypeDescriptor(),
                    Fields,
                    [Pool](const core::Json& Single) {
                        return Pool->ValidatePatchJson(world::EntityId{}, Single, core::FieldFilter::All);
                    },
                    Dropped
                );
            }
            Entry["components"] = std::move(Kept);
        }
    }
    return {Dropped.begin(), Dropped.end()};
}

// A Fast Restart entity's engine state (write-owned components) moves from Components to EngineState: edits may not
// write it, so the staging world checks only the rest; DropWhatTargetLacks checked its values.
void SplitEngineState(SaveGameContents::Entity& Entry, const world::World& Target) {
    core::Json Components = core::Json::MakeObject();
    Entry.EngineState = core::Json::MakeObject();
    for (const auto& [Name, Fields] : Entry.Components.Members()) {
        const world::IComponentPool* const Pool = Target.FindPoolByName(Name);
        (Pool != nullptr && Pool->HasWriteOwner() ? Entry.EngineState : Components)[Name] = Fields;
    }
    Entry.Components = std::move(Components);
}

[[nodiscard]] core::Result<core::Uuid> ReadUuid(std::string_view Path, std::string_view Text) {
    core::Uuid Id;
    if (!core::Uuid::TryParse(Text, Id) || !Id.IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: '{}' is not a Uuid", Path, Text));
    }
    return Id;
}

// Reads the saved entities and players into Contents and checks every entity's components against Target's component
// types in a staging world, as a scene load does: nothing of Target changes.
[[nodiscard]] core::Result<void> ReadSavedEntities(
    const core::Json& EntitiesJson,
    const core::Json& PlayersJson,
    const world::World& Target,
    SaveGameContents& Contents
) {
    const core::FieldFilter Filter = GetSaveFieldFilter(Contents.Scope);
    world::World Staging(Target.GetDeterministicSeed());
    Target.CloneRegisteredComponentsTo(Staging);
    Staging.GetPrefabs() = Target.GetPrefabs();
    std::unordered_set<core::Uuid, core::UuidHasher> Saved;
    for (usize Index = 0; Index < EntitiesJson.Size(); ++Index) {
        const std::string Path = std::format("save.entities[{}]", Index);
        const core::Json& EntryJson = *EntitiesJson.Element(Index);
        std::string UuidText;
        SaveGameContents::Entity Entry;
        Entry.Components = core::Json::MakeObject();
        core::JsonObjectReader Reader(EntryJson, Path);
        Reader.ReadRequired("uuid", UuidText);
        Reader.Read("name", Entry.Name);
        Reader.ReadRaw("components", Entry.Components);
        Reader.Read("spawned_at_runtime", Entry.SpawnedAtRuntime);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        core::Result<core::Uuid> Id = ReadUuid(Path + ".uuid", UuidText);
        if (!Id) {
            return core::Fail(std::move(Id).error());
        }
        Entry.Id = *Id;
        if (Contents.Scope == SaveScope::FastRestart && Entry.Components.IsObject()) {
            SplitEngineState(Entry, Target);
        }
        const world::EntityId Staged = Staging.SpawnWithUuid(Entry.Name, Entry.Id);
        if (!Staged.IsValid()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: Uuid {} is saved twice", Path, UuidText));
        }
        if (core::Result<void> Applied = Staging.ApplyEntityComponentsJson(Staged, Entry.Components, Filter);
            !Applied) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: {}", Path, Applied.error().Message));
        }
        Saved.insert(Entry.Id);
        Contents.Entities.push_back(std::move(Entry));
    }
    if (const std::string RuleErrors = Staging.FindAllComponentRuleErrors(); !RuleErrors.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save.entities break component rules:\n{}", RuleErrors)
        );
    }

    std::set<u32> Slots;
    for (usize Index = 0; Index < PlayersJson.Size(); ++Index) {
        const std::string Path = std::format("save.players[{}]", Index);
        SaveGameContents::Player Player;
        std::string ControlledText;
        core::JsonObjectReader Reader(*PlayersJson.Element(Index), Path);
        Reader.ReadRequired("slot", Player.Slot);
        Reader.ReadRequired("controlled", ControlledText);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return Read;
        }
        if (Player.Slot >= MaxPlayerSlots || !Slots.insert(Player.Slot).second) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}.slot: {} is not a free slot below {}", Path, Player.Slot, MaxPlayerSlots)
            );
        }
        core::Result<core::Uuid> Controlled = ReadUuid(Path + ".controlled", ControlledText);
        if (!Controlled) {
            return core::Fail(std::move(Controlled).error());
        }
        if (!Saved.contains(*Controlled)) {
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

// The save of Source in Scene that Scope holds, without a FastRestart's run.
[[nodiscard]] core::Result<core::Json> WriteSave(const world::World& Source, std::string_view Scene, SaveScope Scope) {
    if (const std::string FormError = core::CheckAssetPathForm(core::AssetPathKind::Scene, Scene); !FormError.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("save: scene '{}': {}", Scene, FormError));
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
    }

    const std::vector<world::EntityId> SavedEntities = CollectSavedEntities(Source, Scope);
    const std::set<world::EntityId> SavedSet(SavedEntities.begin(), SavedEntities.end());
    core::Json Entities = core::Json::MakeArray();
    for (const world::EntityId Entity : SavedEntities) {
        core::Json Entry = Source.SerializeEntity(Entity, Filter);
        if (Source.IsSpawnedAtRuntime(Entity)) {
            Entry["spawned_at_runtime"] = true;
        }
        Entities.PushBack(std::move(Entry));
    }
    core::Json Players = core::Json::MakeArray();
    Source.Each<PlayerComponent>([&](world::EntityId /*PlayerEntity*/, const PlayerComponent& Player) {
        const world::EntityId Controlled = Source.Resolve(Player.Controlled);
        if (Controlled.IsValid() && SavedSet.contains(Controlled)) {
            Players.PushBack(core::Json{{"slot", Player.Slot}, {"controlled", Source.GetUuid(Controlled).ToString()}});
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
        core::TypeBuilder<SavedComponent>("Saved", "Save files keep this entity and its children").Build();
    return Descriptor;
}

const core::TypeDescriptor& SaveGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SaveGameRequest>("SaveGameRequest", "Writes the game into a save slot once the tick ends")
            .Field(
                "Slot",
                &SaveGameRequest::Slot,
                core::FieldFlags::None,
                "Save slot name (a-z, 0-9, '_', '-'): the file saves://<slot>.save.json"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LoadGameRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LoadGameRequest>("LoadGameRequest", "Loads a save slot once the tick ends")
            .Field(
                "Slot",
                &LoadGameRequest::Slot,
                core::FieldFlags::None,
                "Save slot name (a-z, 0-9, '_', '-'): the file saves://<slot>.save.json"
            )
            .Build();
    return Descriptor;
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
    return std::format("saves://{}.save.json", Name);
}

core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene) {
    return WriteSave(Source, Scene, SaveScope::Game);
}

core::Result<core::Json> SaveGameToJson(const world::World& Source, std::string_view Scene, const FastRestartRun& Run) {
    core::Result<core::Json> Root = WriteSave(Source, Scene, SaveScope::FastRestart);
    if (Root) {
        (*Root)["scope"] = std::string(core::EnumName(SaveScope::FastRestart));
        (*Root)["tick"] = Run.Tick;
        (*Root)["paused"] = Run.Paused;
        (*Root)["scene_edits"] = Run.SceneEdits;
    }
    return Root;
}

core::Result<SaveGameContents> SaveGameFromJson(core::Json Root, const world::World& Target, SaveScope Scope) {
    if (core::Result<void> Upgraded = core::UpgradeSchemaVersion(Root, SaveUpgradeSteps); !Upgraded) {
        return core::Fail(std::move(Upgraded).error().WithContext("save"));
    }
    // Only a Fast Restart file names its scope.
    const core::Json* const ScopeJson = Root.Find("scope");
    const bool FastRestartFile =
        ScopeJson != nullptr && *ScopeJson == core::Json(std::string(core::EnumName(SaveScope::FastRestart)));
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
    std::string ScopeText;
    core::Json Resources = core::Json::MakeObject();
    core::Json EntitiesJson = core::Json::MakeArray();
    core::Json PlayersJson = core::Json::MakeArray();
    core::JsonObjectReader Reader(Root, "save");
    Reader.Read("schema_version", Version);
    Reader.ReadRequired("scene", Scene);
    Reader.Read("game_state", StateName);
    Reader.ReadRaw("game_resources", Resources);
    Reader.ReadRaw("entities", EntitiesJson);
    Reader.ReadRaw("players", PlayersJson);
    Reader.Read("uuid_counter", Contents.UuidCounter);
    if (Scope == SaveScope::FastRestart) {
        Contents.Run.SceneEdits = core::Json::MakeObject();
        Reader.Read("scope", ScopeText);
        Reader.Read("tick", Contents.Run.Tick);
        Reader.Read("paused", Contents.Run.Paused);
        Reader.ReadRaw("scene_edits", Contents.Run.SceneEdits);
    }
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }

    if (!EntitiesJson.IsArray() || !PlayersJson.IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "save.entities and save.players: expected arrays");
    }
    core::Result<core::ScenePath> ScenePath = core::FieldCodec<core::ScenePath>::FromJson(core::Json(Scene));
    if (!ScenePath || !ScenePath->IsSet()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("save.scene '{}': {}", Scene, ScenePath ? "is empty" : ScenePath.error().Message)
        );
    }
    Contents.Scene = *std::move(ScenePath);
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
    core::Result<std::vector<world::GameResourceSetter>> Setters =
        Target.ReadGameResources(Resources, GetSaveFieldFilter(Scope));
    if (!Setters) {
        return core::Fail(std::move(Setters).error().WithContext("save"));
    }
    Contents.GameResources = *std::move(Setters);
    if (core::Result<void> Read = ReadSavedEntities(EntitiesJson, PlayersJson, Target, Contents); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Contents;
}

void RegisterSaveGameTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<SavedComponent>();
    TargetWorld.RegisterRequest<SaveGameRequest>();
    TargetWorld.RegisterRequest<LoadGameRequest>();
}

}  // namespace plana::gameplay
