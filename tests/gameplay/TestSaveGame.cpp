#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include "PlayerJoin.h"
#include "RuntimeWriteKey.h"
#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

enum class SaveFlowState : u8 {
    Title,
    Playing,
};

struct ProgressResource {
    static constexpr std::string_view ResourceName = "Progress";
    u32 KeysFound = 0;
    bool CellarDoorOpen = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ProgressResource>("Test game resource: keys found and doors opened.")
                .Field("KeysFound", &ProgressResource::KeysFound)
                .Field("CellarDoorOpen", &ProgressResource::CellarDoorOpen)
                .Build();
        return Descriptor;
    }
};

class SaveGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "save_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameState(SaveFlowState::Title);
        Components.RegisterGameResource<ProgressResource>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar&) override {}
};

u32 RoomJoins = 0;

using RoomJoinWorld = gameplay::GameWorld<world::Reads<world::NameComponent>, world::Writes<gameplay::PlayerComponent>>;

void TakeHero(RoomJoinWorld& World, gameplay::PlayerComponent& Player) {
    ++RoomJoins;
    World.Each<world::NameComponent>([&](world::EntityId Entity, const world::NameComponent& Name) {
        if (Name.Name == "Hero") {
            Player.Controlled = World.MakeRef(Entity);
        }
    });
}

class RoomGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "save_rooms";
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.AddOnPlayerJoined({.Name = "save_rooms.take_hero"}, TakeHero);
    }
};

constexpr std::string_view RoomScene = R"({
  "schema_version": 5,
  "scene_name": "save_rooms",
  "entities": [
    {"uuid": "00000000-0000-4000-8000-00000000000a", "name": "Door",
     "components": {"Saved": {}, "Transform": {"position": [0.0, 0.0, 0.0]}}},
    {"uuid": "00000000-0000-4000-8000-00000000000b", "name": "Key",
     "components": {"Saved": {}, "Transform": {"position": [1.0, 0.0, 0.0]}}},
    {"uuid": "00000000-0000-4000-8000-00000000000c", "name": "Hero",
     "components": {"Saved": {}, "Transform": {"position": [0.0, 0.0, 5.0]}}},
    {"uuid": "00000000-0000-4000-8000-00000000000d", "name": "Lamp",
     "components": {"Transform": {"position": [2.0, 0.0, 0.0]}}}
  ]
})";

[[nodiscard]] core::WorldPosition64 PositionOf(const world::World& Source, std::string_view Name) {
    const world::EntityId Entity = Source.FindEntityByName(Name);
    REQUIRE(Entity.IsValid());
    return Source.Get<world::TransformComponent>(Entity).Position;
}

void MoveTo(world::World& Target, std::string_view Name, core::WorldPosition64 Position) {
    const world::EntityId Entity = Target.FindEntityByName(Name);
    REQUIRE(Entity.IsValid());
    {
        auto Edited = Target.Get<world::TransformComponent>(Entity);
        Edited.Position = Position;
        Target.Set(Entity, Edited);
    }
}

void WriteFile(const std::filesystem::path& Path, std::string_view Text) {
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    Stream << Text;
}

[[nodiscard]] core::Json ReadJsonFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
    return core::Json::Parse(Text).value_or(core::Json());
}

[[nodiscard]] usize CountErrors(const runtime::Runtime& Engine, u64 After, std::string_view Text) {
    const core::LogHistoryReadResult Logs = Engine.GetLogHistory().Read(After, core::LogLevel::Error, 64);
    return static_cast<usize>(std::ranges::count_if(Logs.Entries, [Text](const core::LogHistoryEntry& Entry) {
        return Entry.Message.find(Text) != std::string::npos;
    }));
}

}  // namespace

TEST_CASE("A save slot name is a portable file name", "[gameplay]") {
    CHECK(test::ValueOf(gameplay::GetSaveSlotPath("checkpoint"_id)) == "save://checkpoint.save.json");
    CHECK(test::ValueOf(gameplay::GetSaveSlotPath("slot_2-b"_id)) == "save://slot_2-b.save.json");
    for (const std::string_view Bad : {"", "Slot1", "../escape", "a/b", "a b", "slot.json"}) {
        const core::Result<std::string> Path = gameplay::GetSaveSlotPath(core::StringId::FromText(Bad));
        REQUIRE_FALSE(Path);
        CHECK(Path.error().Code == core::ErrorCode::InvalidData);
    }
    CHECK_FALSE(gameplay::GetSaveSlotPath(core::StringId::FromText(std::string(65, 'a'))));
}

TEST_CASE("SaveGameFromJson checks a save against the game before anything changes", "[gameplay]") {
    world::World TargetWorld;
    TargetWorld.RegisterGameResource<ProgressResource>();
    REQUIRE(gameplay::SetGameStates(TargetWorld, {"Title"_id, "Playing"_id}, "Title"_id));
    TargetWorld.TryGetResource<ProgressResource>()->KeysFound = 4;

    const core::Json Valid{
        {"schema_version", gameplay::GetSaveSchemaVersion()},
        {"scene", "engine://scenes/default_sandbox.scene.json"},
        {"game_state", "Playing"},
        {"game_resources", {{"Progress", {{"keys_found", 2}, {"cellar_door_open", true}}}}},
    };
    core::Result<gameplay::SaveGameContents> Read =
        gameplay::SaveGameFromJson(Valid, TargetWorld, gameplay::SaveScope::Game);
    REQUIRE(Read);
    CHECK(Read->Scene.GetPath() == "engine://scenes/default_sandbox.scene.json");
    CHECK(Read->GameState == "Playing"_id);
    REQUIRE(Read->GameResources.size() == 1u);
    CHECK(TargetWorld.TryGetResource<ProgressResource>()->KeysFound == 4u);
    Read->GameResources.front()(TargetWorld);
    CHECK(TargetWorld.TryGetResource<ProgressResource>()->KeysFound == 2u);
    CHECK(TargetWorld.TryGetResource<ProgressResource>()->CellarDoorOpen);

    const auto ErrorOf = [&TargetWorld](core::Json Root) {
        core::Result<gameplay::SaveGameContents> Refused =
            gameplay::SaveGameFromJson(std::move(Root), TargetWorld, gameplay::SaveScope::Game);
        REQUIRE_FALSE(Refused);
        return Refused.error();
    };
    core::Json Newer = Valid;
    Newer["schema_version"] = gameplay::GetSaveSchemaVersion() + 1;
    CHECK(ErrorOf(Newer).Code == core::ErrorCode::Unsupported);
    core::Json UnknownState = Valid;
    UnknownState["game_state"] = "Credits";
    CHECK(ErrorOf(UnknownState).Message.find("'Credits' is not a state of this game") != std::string::npos);
    core::Json UnknownResource = Valid;
    UnknownResource["game_resources"]["Inventory"] = core::Json::MakeObject();
    CHECK(ErrorOf(UnknownResource).Message.find("'Inventory' is not a game resource") != std::string::npos);
    core::Json BadField = Valid;
    BadField["game_resources"]["Progress"]["keys_found"] = "two";
    CHECK(ErrorOf(BadField).Code == core::ErrorCode::InvalidData);
    core::Json BadScene = Valid;
    BadScene["scene"] = "scenes/house.json";
    CHECK(ErrorOf(BadScene).Code == core::ErrorCode::InvalidData);
    core::Json UnknownKey = Valid;
    UnknownKey["checksum"] = 1;
    CHECK(ErrorOf(UnknownKey).Message.find("checksum") != std::string::npos);
    CHECK(TargetWorld.TryGetResource<ProgressResource>()->KeysFound == 2u);
}

TEST_CASE(
    "SaveGameRequest writes the scene, state and game resources; LoadGameRequest brings them back",
    "[gameplay][runtime]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_save_game");
    SaveGameModule Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-save-game", "engine://scenes/default_sandbox.scene.json");
    Config.SaveDirectory = Saves.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();
    const auto* State = std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);

    REQUIRE(Engine.StepFrame());
    LiveWorld.SendRequest(gameplay::ChangeGameState(SaveFlowState::Playing));
    REQUIRE(Engine.StepFrame());
    REQUIRE(State->Current == "Playing"_id);

    auto* Progress = LiveWorld.TryGetResource<ProgressResource>();
    Progress->KeysFound = 2;
    Progress->CellarDoorOpen = true;
    LiveWorld.SendRequest(gameplay::SaveGameRequest{.Slot = "checkpoint"_id});
    REQUIRE(Engine.StepFrame());
    const core::Json Written = ReadJsonFile(Saves.Path / "checkpoint.save.json");
    CHECK(
        Written ==
        core::Json{
            {"schema_version", gameplay::GetSaveSchemaVersion()},
            {"scene", "engine://scenes/default_sandbox.scene.json"},
            {"game_state", "Playing"},
            {"game_resources", {{"Progress", {{"keys_found", 2}, {"cellar_door_open", true}}}}},
        }
    );

    Progress->KeysFound = 5;
    Progress->CellarDoorOpen = false;
    LiveWorld.SendRequest(gameplay::ChangeGameState(SaveFlowState::Title));
    REQUIRE(Engine.StepFrame());
    REQUIRE(State->Current == "Title"_id);
    const world::EntityId Spill = LiveWorld.Spawn("Spill");
    const world::EntityId Renamed = LiveWorld.FindEntityByName("Props");
    LiveWorld.Get<world::NameComponent>(Renamed).Name = "Floor";
    Engine.GetSceneEdits().RecordName(LiveWorld, Renamed);
    LiveWorld.SendRequest(gameplay::LoadGameRequest{.Slot = "checkpoint"_id});
    REQUIRE(Engine.StepFrame());
    CHECK_FALSE(LiveWorld.IsAlive(Spill));
    CHECK(LiveWorld.FindEntityByName("Floor").IsValid());
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
    Progress = LiveWorld.TryGetResource<ProgressResource>();
    CHECK(Progress->KeysFound == 2u);
    CHECK(Progress->CellarDoorOpen);
    CHECK(State->Current == "Title"_id);
    REQUIRE(Engine.StepFrame());
    CHECK(State->Current == "Playing"_id);

    REQUIRE(LiveWorld.SendRequestJson("SaveGameRequest", {{"slot", "agent"}}));
    REQUIRE(Engine.StepFrame());
    CHECK(std::filesystem::exists(Saves.Path / "agent.save.json"));
}

TEST_CASE("A door saved while it opens ends its move after a load and closes again", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Root("plana_kinematic_mover");
    std::filesystem::create_directories(Root.Path / "scenes");
    std::ofstream(Root.Path / "scenes" / "door.scene.json", std::ios::binary) << R"({
  "schema_version": 5, "scene_name": "door",
  "entities": [
    {"uuid": "00000000-0000-4000-8000-00000000000a", "name": "Door",
     "components": {"Saved": {}, "Transform": {"position": [0.0, 1.0, 0.0]}, "KinematicMover": {"move_duration_sec": 0.5}}}
  ]
})";
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-kinematic-mover-save", "game://scenes/door.scene.json");
    Config.GameContentRootDirectory = Root.Path.string();
    Config.SaveDirectory = (Root.Path / "saves").string();
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& WorldRef = Engine.GetWorld();
    const auto DoorY = [&] {
        return WorldRef.Get<world::TransformComponent>(WorldRef.FindEntityByName("Door")).Position.Y;
    };
    const auto MoveDoor = [&](f32 OffsetY) {
        WorldRef.SendRequest(
            gameplay::MoverMoveRequest{
                .Mover = WorldRef.MakeRef(WorldRef.FindEntityByName("Door")),
                .OffsetM = core::Vec3{0.0f, OffsetY, 0.0f},
            }
        );
    };
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    MoveDoor(2.0f);
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    WorldRef.SendRequest(gameplay::SaveGameRequest{.Slot = "door"_id});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const f64 HalfOpenY = DoorY();
    REQUIRE(HalfOpenY > 1.1);
    REQUIRE(HalfOpenY < 2.9);
    WorldRef.SendRequest(gameplay::LoadGameRequest{.Slot = "door"_id});
    REQUIRE(Engine.StepFrames(120) == 120ULL);
    CHECK(DoorY() == Catch::Approx(3.0));

    WorldRef.SendRequest(gameplay::SaveGameRequest{.Slot = "door"_id});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    WorldRef.SendRequest(gameplay::LoadGameRequest{.Slot = "door"_id});
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    MoveDoor(2.0f);
    REQUIRE(Engine.StepFrames(120) == 120ULL);
    CHECK(DoorY() == Catch::Approx(3.0));
    MoveDoor(0.0f);
    REQUIRE(Engine.StepFrames(120) == 120ULL);
    CHECK(DoorY() == Catch::Approx(1.0));
}

TEST_CASE("A replay starts from the save the game loaded and the state it asked for", "[gameplay][runtime][replay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_save_game_replay");
    SaveGameModule Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-save-game-replay", "engine://scenes/default_sandbox.scene.json");
    Config.SaveDirectory = Saves.Path.string();
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();
    const auto CurrentState = [&LiveWorld] {
        return std::as_const(LiveWorld).TryGetResource<gameplay::GameStateResource>()->Current;
    };
    const auto KeysFound = [&LiveWorld] {
        return std::as_const(LiveWorld).TryGetResource<ProgressResource>()->KeysFound;
    };
    u32 ExpectedKeys = 0;

    SECTION("a request sent before the first tick") {
        REQUIRE(Engine.SendRecordedRequest("GameStateChangeRequest", {{"next", "Playing"}}));
    }
    SECTION("a scene the game loads with a next state") {
        REQUIRE(Engine.StepFrame());
        LiveWorld.SendRequest(gameplay::SceneLoadRequest{.NextState = "Playing"_id});
        REQUIRE(Engine.StepFrame());
    }
    SECTION("a save the game loads") {
        LiveWorld.SendRequest(gameplay::ChangeGameState(SaveFlowState::Playing));
        REQUIRE(Engine.StepFrame());
        LiveWorld.TryGetResource<ProgressResource>()->KeysFound = 2;
        LiveWorld.SendRequest(gameplay::SaveGameRequest{.Slot = "checkpoint"_id});
        REQUIRE(Engine.StepFrame());
        LiveWorld.SendRequest(gameplay::ChangeGameState(SaveFlowState::Title));
        REQUIRE(Engine.StepFrame());
        LiveWorld.SendRequest(gameplay::LoadGameRequest{.Slot = "checkpoint"_id});
        REQUIRE(Engine.StepFrame());
        ExpectedKeys = 2;
    }
    SECTION("a world rebuilt while playing") {
        LiveWorld.SendRequest(gameplay::ChangeGameState(SaveFlowState::Playing));
        REQUIRE(Engine.StepFrame());
        LiveWorld.TryGetResource<ProgressResource>()->KeysFound = 3;
        REQUIRE(Engine.RebuildWorld());
        ExpectedKeys = 3;
    }

    REQUIRE(Engine.StepFrames(3) == 3u);
    REQUIRE(CurrentState() == "Playing"_id);
    REQUIRE(KeysFound() == ExpectedKeys);
    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);

    LiveWorld.TryGetResource<ProgressResource>()->KeysFound = 9;
    LiveWorld.SendRequest(gameplay::ChangeGameState(SaveFlowState::Title));
    REQUIRE(Engine.StepFrame());
    for (i32 Pass = 0; Pass < 2; ++Pass) {
        const core::Result<core::Json> Again = Pass == 0 ? *Recording : Engine.BuildInputRecording();
        REQUIRE(Again);
        REQUIRE(Engine.StartReplay(*Again, -1.0));
        for (u32 Frame = 0; Frame < 100 && Engine.IsReplayActive(); ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        CHECK(Engine.InspectReplay()["result"]["matches"] == true);
        CHECK(CurrentState() == "Playing"_id);
        CHECK(KeysFound() == ExpectedKeys);
    }
}

TEST_CASE("A save and a load of one slot in one tick load the old save", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_save_and_load");
    SaveGameModule Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-save-and-load", "engine://scenes/default_sandbox.scene.json");
    Config.SaveDirectory = Saves.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& World = Engine.GetWorld();
    REQUIRE(Engine.StepFrame());
    World.TryGetResource<ProgressResource>()->KeysFound = 2;
    World.SendRequest(gameplay::SaveGameRequest{.Slot = "auto"_id});
    REQUIRE(Engine.StepFrame());

    World.TryGetResource<ProgressResource>()->KeysFound = 9;
    World.SendRequest(gameplay::SaveGameRequest{.Slot = "auto"_id});
    World.SendRequest(gameplay::LoadGameRequest{.Slot = "auto"_id});
    REQUIRE(Engine.StepFrame());
    CHECK(World.TryGetResource<ProgressResource>()->KeysFound == 2u);

    World.TryGetResource<ProgressResource>()->KeysFound = 9;
    World.SendRequest(gameplay::SaveGameRequest{.Slot = "other"_id});
    World.SendRequest(gameplay::LoadGameRequest{.Slot = "auto"_id});
    REQUIRE(Engine.StepFrame());
    CHECK(World.TryGetResource<ProgressResource>()->KeysFound == 2u);
    CHECK(ReadJsonFile(Saves.Path / "other.save.json")["game_resources"]["Progress"]["keys_found"] == 9u);
}

TEST_CASE("A save that cannot load leaves the running game as it is", "[gameplay][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_save_game_broken");
    SaveGameModule Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-save-game-broken", "engine://scenes/default_sandbox.scene.json");
    Config.SaveDirectory = Saves.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();
    REQUIRE(Engine.StepFrame());

    const std::string Version = std::to_string(gameplay::GetSaveSchemaVersion());
    const std::string Scene = R"("scene": "engine://scenes/default_sandbox.scene.json")";
    WriteFile(Saves.Path / "truncated.save.json", R"({"schema_version": )" + Version + ", " + Scene);
    WriteFile(
        Saves.Path / "newer.save.json",
        R"({"schema_version": )" + std::to_string(gameplay::GetSaveSchemaVersion() + 1) + ", " + Scene + "}"
    );
    WriteFile(Saves.Path / "unversioned.save.json", "{" + Scene + "}");
    WriteFile(
        Saves.Path / "foreign.save.json",
        R"({"schema_version": )" + Version + ", " + Scene + R"(, "game_resources": {"Inventory": {}}})"
    );
    WriteFile(
        Saves.Path / "missing_scene.save.json",
        R"({"schema_version": )" + Version + R"(, "scene": "engine://scenes/missing.scene.json"})"
    );

    LiveWorld.TryGetResource<ProgressResource>()->KeysFound = 3;
    const world::EntityId Kept = LiveWorld.Spawn("Kept");
    for (const std::string_view Slot : {"truncated", "newer", "unversioned", "foreign", "missing_scene", "Bad Slot"}) {
        INFO(Slot);
        const u64 Start = Engine.GetLogHistory().GetLastSequence();
        LiveWorld.SendRequest(gameplay::LoadGameRequest{.Slot = core::StringId::FromText(Slot)});
        REQUIRE(Engine.StepFrame());
        CHECK(CountErrors(Engine, Start, "Load of save slot") == 1u);
        CHECK(LiveWorld.IsAlive(Kept));
        CHECK(LiveWorld.TryGetResource<ProgressResource>()->KeysFound == 3u);
    }

    Engine.ClearWorldScene();
    const u64 Start = Engine.GetLogHistory().GetLastSequence();
    LiveWorld.SendRequest(gameplay::SaveGameRequest{.Slot = "no_scene"_id});
    REQUIRE(Engine.StepFrame());
    CHECK(CountErrors(Engine, Start, "Save of save slot 'no_scene' failed") == 1u);
    CHECK_FALSE(std::filesystem::exists(Saves.Path / "no_scene.save.json"));
}

TEST_CASE(
    "Saved entities come back over the reloaded scene; a player steering one comes back without joining again",
    "[gameplay][runtime]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_save_rooms");
    const test::ScopedTemporaryDirectory GameRoot("plana_save_rooms_game");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    WriteFile(GameRoot.Path / "scenes" / "rooms.scene.json", RoomScene);
    RoomJoins = 0;
    RoomGameModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-save-rooms", "game://scenes/rooms.scene.json");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    Config.SaveDirectory = Saves.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    world::World& LiveWorld = Engine.GetWorld();
    REQUIRE(Engine.StepFrame());
    REQUIRE(RoomJoins == 1u);

    MoveTo(LiveWorld, "Door", {0.0, 3.0, 0.0});
    REQUIRE(LiveWorld.IsAlive(LiveWorld.FindEntityByName("Key")));
    LiveWorld.Despawn(LiveWorld.FindEntityByName("Key"));
    MoveTo(LiveWorld, "Hero", {4.0, 0.0, 4.0});
    MoveTo(LiveWorld, "Lamp", {9.0, 9.0, 9.0});
    const world::EntityId Ember =
        LiveWorld.SpawnAtRuntime(runtime::RuntimeWrite, "Ember", core::Uuid::FromName("plana://test/ember"));
    REQUIRE(Ember.IsValid());
    LiveWorld.AddOrReplace<gameplay::SavedComponent>(Ember);
    LiveWorld.AddOrReplace<world::TransformComponent>(Ember, world::TransformComponent{.Position = {7.0, 0.0, 0.0}});
    LiveWorld.SendRequest(gameplay::SaveGameRequest{.Slot = "rooms"_id});
    REQUIRE(Engine.StepFrame());

    const core::Json Written = ReadJsonFile(Saves.Path / "rooms.save.json");
    REQUIRE(Written["entities"].Size() == 3u);
    CHECK(
        Written["players"] ==
        core::Json::MakeArray(
            {{{"person", runtime::DefaultPerson.ToString()},
              {"slot", 0},
              {"controlled", "00000000-0000-4000-8000-00000000000c"}}}
        )
    );

    MoveTo(LiveWorld, "Door", {0.0, 9.0, 0.0});
    REQUIRE(LiveWorld.IsAlive(LiveWorld.FindEntityByName("Ember")));
    LiveWorld.Despawn(LiveWorld.FindEntityByName("Ember"));
    LiveWorld.SendRequest(gameplay::LoadGameRequest{.Slot = "rooms"_id});
    REQUIRE(Engine.StepFrame());
    CHECK(PositionOf(LiveWorld, "Door") == core::WorldPosition64{0.0, 3.0, 0.0});
    CHECK_FALSE(LiveWorld.FindEntityByName("Key").IsValid());
    CHECK(PositionOf(LiveWorld, "Hero") == core::WorldPosition64{4.0, 0.0, 4.0});
    CHECK(PositionOf(LiveWorld, "Lamp") == core::WorldPosition64{2.0, 0.0, 0.0});
    const world::EntityId Restored = LiveWorld.FindEntityByName("Ember");
    REQUIRE(Restored.IsValid());
    CHECK(LiveWorld.IsSpawnedAtRuntime(Restored));
    CHECK(PositionOf(LiveWorld, "Ember") == core::WorldPosition64{7.0, 0.0, 0.0});

    REQUIRE(Engine.StepFrame());
    CHECK(RoomJoins == 1u);
    usize Players = 0;
    LiveWorld.Each<gameplay::PlayerComponent>([&](world::EntityId, const gameplay::PlayerComponent& Player) {
        ++Players;
        CHECK(Player.Slot == 0u);
        CHECK(LiveWorld.Resolve(Player.Controlled) == LiveWorld.FindEntityByName("Hero"));
    });
    CHECK(Players == 1u);

    core::Json Foreign = Written;
    Foreign["entities"][0]["components"]["Wobble"] = core::Json::MakeObject();
    WriteFile(Saves.Path / "foreign_entity.save.json", core::ToCompactJsonText(Foreign));
    MoveTo(LiveWorld, "Door", {0.0, 5.0, 0.0});
    const u64 Start = Engine.GetLogHistory().GetLastSequence();
    LiveWorld.SendRequest(gameplay::LoadGameRequest{.Slot = "foreign_entity"_id});
    REQUIRE(Engine.StepFrame());
    CHECK(CountErrors(Engine, Start, "Load of save slot") == 1u);
    CHECK(PositionOf(LiveWorld, "Door") == core::WorldPosition64{0.0, 5.0, 0.0});
}

TEST_CASE("SaveGameFromJson upgrades an old save schema version before checking and restoring it", "[gameplay]") {
    world::World TargetWorld;
    TargetWorld.RegisterGameResource<ProgressResource>();
    REQUIRE(gameplay::SetGameStates(TargetWorld, {"Title"_id, "Playing"_id}, "Title"_id));

    constexpr core::SchemaUpgradeStep RenameSaveKeysV1ToV2 = [](core::Json& Root) -> core::Result<void> {
        const core::Json* const Level = Root.Find("level");
        if (Level == nullptr) {
            return core::Fail(core::ErrorCode::InvalidData, "level: missing");
        }
        Root["scene"] = *Level;
        Root.Erase("level");
        if (core::Json* const Resources = Root.Find("game_resources"); Resources != nullptr && Resources->IsObject()) {
            if (core::Json* const Progress = Resources->Find("Progress"); Progress != nullptr && Progress->IsObject()) {
                if (const core::Json* const OldKeys = Progress->Find("keys"); OldKeys != nullptr) {
                    (*Progress)["keys_found"] = *OldKeys;
                    Progress->Erase("keys");
                }
            }
        }
        return {};
    };
    constexpr std::array<core::SchemaUpgradeStep, 1> Steps = {RenameSaveKeysV1ToV2};

    const core::Json OldSave{
        {"schema_version", 1},
        {"level", "engine://scenes/default_sandbox.scene.json"},
        {"game_state", "Playing"},
        {"game_resources", {{"Progress", {{"keys", 3}, {"cellar_door_open", true}}}}},
    };
    core::Result<gameplay::SaveGameContents> Upgraded =
        gameplay::SaveGameFromJson(OldSave, TargetWorld, gameplay::SaveScope::Game, Steps);
    REQUIRE(Upgraded);
    CHECK(Upgraded->Scene.GetPath() == "engine://scenes/default_sandbox.scene.json");
    CHECK(Upgraded->GameState == "Playing"_id);
    REQUIRE(Upgraded->GameResources.size() == 1u);
    Upgraded->GameResources.front()(TargetWorld);
    CHECK(TargetWorld.TryGetResource<ProgressResource>()->KeysFound == 3u);
    CHECK(TargetWorld.TryGetResource<ProgressResource>()->CellarDoorOpen);
}
