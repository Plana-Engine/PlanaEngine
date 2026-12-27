#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "GameSession.h"
#include "RendererGpuTypes.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPlayerJoin.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/horror_sample/Chaser.h"
#include "plana/games/horror_sample/Checkpoints.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Drawers.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Hiding.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/horror_sample/Hud.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Memos.h"
#include "plana/games/horror_sample/Noises.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace {

using plana::games::horror_sample::DoorComponent;
using plana::games::horror_sample::KeyRingComponent;

using SampleSession = plana::test::GameSession<plana::games::horror_sample::HorrorSampleModule>;

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(const std::filesystem::path& SaveDirectory = {}) {
    plana::runtime::RuntimeConfig Config =
        plana::test::MakeGameSessionConfig("plana-horror-sample", "game://scenes/horror_sample.scene.json");
    Config.SaveDirectory = SaveDirectory.string();
    return Config;
}

void StartRound(SampleSession& Session) {
    Session.Step(1, {{"Actions", {"interact"}}});
    Session.Step(1);
}

[[nodiscard]] plana::core::Json GameStateName(SampleSession& Session) {
    return Session.Call("engine_state", {{"Subsystem", "game"}})["GameState"];
}

// Everything the tests compare about a round. Too slow for every frame.
[[nodiscard]] plana::core::Json GameState(SampleSession& Session) {
    using plana::core::Json;
    const auto Entities = [&Session](const char* Component) {
        return Session.Call("world_query", {{"WithComponents", Json::MakeArray({Component})}})["Entities"];
    };
    Json Chasers = Json::MakeArray();
    const Json ChaserEntities = Entities("Chaser");
    for (const Json& Entity : ChaserEntities.Elements()) {
        Chasers.PushBack(
            {{"Name", Entity["Name"]}, {"Controlled", Entity["Components"]["AiController"]["Controlled"]}}
        );
    }
    Json Rings = Json::MakeArray();
    const Json RingEntities = Entities("KeyRing");
    for (const Json& Entity : RingEntities.Elements()) {
        Rings.PushBack({{"Name", Entity["Name"]}, {"Keys", Entity["Components"]["KeyRing"]["Keys"]}});
    }
    Json Doors = Json::MakeArray();
    const Json DoorEntities = Entities("Door");
    for (const Json& Entity : DoorEntities.Elements()) {
        const Json& Door = Entity["Components"]["Door"];
        Doors.PushBack({
            {"Name", Entity["Name"]},
            {"RequiredKey", Door["RequiredKey"]},
            {"Unlocked", Door["Unlocked"]},
            {"Open", Door["Open"]},
        });
    }
    Json Pickups = Json::MakeArray();
    const Json PickupEntities = Entities("KeyPickup");
    for (const Json& Entity : PickupEntities.Elements()) {
        Pickups.PushBack({{"Name", Entity["Name"]}, {"Key", Entity["Components"]["KeyPickup"]["Key"]}});
    }
    return Json{
        {"State", GameStateName(Session)},
        {"Chasers", std::move(Chasers)},
        {"KeyRings", std::move(Rings)},
        {"Doors", std::move(Doors)},
        {"KeyPickups", std::move(Pickups)},
    };
}

[[nodiscard]] std::string NameOf(const plana::world::World& World, plana::world::EntityId Entity) {
    if (!Entity.IsValid() || !World.IsAlive(Entity)) {
        return {};
    }
    const auto* Name = World.TryGet<plana::world::NameComponent>(Entity);
    return Name != nullptr ? Name->Name : std::string{};
}

[[nodiscard]] const plana::core::Json* FindByName(const plana::core::Json& List, const std::string& Name) {
    for (const plana::core::Json& Item : List.Elements()) {
        if (Item["Name"] == Name) {
            return &Item;
        }
    }
    return nullptr;
}

[[nodiscard]] plana::world::EntityId FindPlayerCharacter(plana::world::World& World) {
    plana::world::EntityId Character{};
    World.Each<plana::gameplay::PlayerComponent>([&](plana::world::EntityId /*Entity*/,
                                                     const plana::gameplay::PlayerComponent& Player) {
        Character = World.Resolve(Player.Controlled);
    });
    return Character;
}

[[nodiscard]] bool StandAndAimAt(
    SampleSession& Session,
    plana::world::EntityId Character,
    plana::f64 X,
    plana::f64 Z,
    plana::world::EntityId Target
) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {X, 0.0, Z}});
    f32 SensitivityDegPerUnit = 0.0f;
    World.Each<gameplay::FirstPersonCameraComponent>([&](world::EntityId /*Entity*/,
                                                         const gameplay::FirstPersonCameraComponent& Rig) {
        SensitivityDegPerUnit = Rig.LookSensitivityDegPerUnit;
    });
    REQUIRE(SensitivityDegPerUnit > 0.0f);
    Session.Step(1, {{"LookDelta", {0.0, -200.0 / SensitivityDegPerUnit}}});
    Session.Step(1);
    for (i32 Degree = 0; Degree < 180; ++Degree) {
        const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(Character);
        REQUIRE(Focus != nullptr);
        if (World.Resolve(Focus->Focused) == Target) {
            return true;
        }
        Session.Step(1, {{"LookDelta", {0.0, 1.0 / SensitivityDegPerUnit}}});
    }
    return false;
}

[[nodiscard]] bool CutsceneRunning(plana::world::World& World) {
    bool Running = false;
    World.Each<plana::world::SequencePlayerRuntimeComponent>(
        [&](plana::world::EntityId /*Entity*/, const plana::world::SequencePlayerRuntimeComponent& Player) {
            Running = Running || Player.IsRunning();
        }
    );
    return Running;
}

// Presses interact and waits a second, and for a cutscene it started (the chaser's reveal) to end.
void PressInteract(SampleSession& Session) {
    Session.Step(1, {{"Actions", {"interact"}}});
    Session.Step(60);
    for (plana::i32 Second = 0; Second < 10 && CutsceneRunning(Session.Engine.GetWorld()); ++Second) {
        Session.Step(60);
    }
}

[[nodiscard]] std::vector<std::string> SoundsPlaying(SampleSession& Session) {
    std::vector<std::string> Names;
    const plana::core::Json Inspected = Session.Engine.GetAudioEngine().Inspect();
    for (const plana::core::Json& Stream : Inspected["Streams"].Elements()) {
        if (Stream["Playing"] != true) {
            continue;  // Opened ahead and paused, such as a cutscene's sound before the cutscene plays.
        }
        const std::string* Name = Stream["Name"].AsString();
        Names.push_back(Name != nullptr ? *Name : std::string{});
    }
    return Names;
}

[[nodiscard]] const plana::world::GlobalTransformComponent& CameraView(plana::world::World& World) {
    const plana::world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    const auto* View = World.TryGet<plana::world::GlobalTransformComponent>(Camera);
    REQUIRE(View != nullptr);
    return *View;
}

[[nodiscard]] plana::f32 LookUnitsPerDeg(plana::world::World& World) {
    plana::f32 SensitivityDegPerUnit = 0.0f;
    World.Each<plana::gameplay::FirstPersonCameraComponent>(
        [&](plana::world::EntityId /*Entity*/, const plana::gameplay::FirstPersonCameraComponent& Rig) {
            SensitivityDegPerUnit = Rig.LookSensitivityDegPerUnit;
        }
    );
    REQUIRE(SensitivityDegPerUnit > 0.0f);
    return 1.0f / SensitivityDegPerUnit;
}

[[nodiscard]] plana::core::Json LookToward(plana::world::World& World, const plana::core::Vec3& Direction) {
    using namespace plana;
    const core::Vec3 Forward = CameraView(World).GetForward();
    const core::Vec3 Wanted = glm::normalize(Direction);
    const f32 TurnDeg =
        core::ToDegrees(core::WrapSigned(core::Radians{core::YawRadOf(Wanted) - core::YawRadOf(Forward)})).Value;
    const f32 DownDeg = core::ToDegrees(core::Radians{std::asin(-Wanted.y) - std::asin(-Forward.y)}).Value;
    const f32 Units = LookUnitsPerDeg(World);
    return core::Json{{"LookDelta", {-TurnDeg * Units, DownDeg * Units}}};
}

[[nodiscard]] bool RunTo(SampleSession& Session, plana::f64 X, plana::f64 Z) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    for (i32 Leg = 0; Leg < 200; ++Leg) {
        const auto* State = World.TryGetResource<gameplay::GameStateResource>();
        if (State == nullptr || !State->IsIn(games::horror_sample::HorrorState::Playing)) {
            return false;
        }
        const core::WorldPosition64 At = World.Get<world::TransformComponent>(Character).Position;
        const core::Vec3 Toward{static_cast<f32>(X - At.X), 0.0f, static_cast<f32>(Z - At.Z)};
        const f32 DistanceM = glm::length(Toward);
        if (DistanceM < 0.3f) {
            Session.Step(10);  // Come to a stop.
            return true;
        }
        Session.Step(1, LookToward(World, Toward));
        const i32 Frames = std::clamp(static_cast<i32>(DistanceM / 4.5f * 60.0f), 1, 8);
        Session.Step(Frames, {{"Keys", {"KeyW", "LeftShift"}}});
    }
    return false;
}

[[nodiscard]] bool UseAt(
    SampleSession& Session,
    plana::world::EntityId Target,
    plana::f64 X,
    plana::f64 Y,
    plana::f64 Z
) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    const core::WorldPosition64 Eye = CameraView(World).Position;
    Session.Step(
        1,
        LookToward(
            World,
            core::Vec3{static_cast<f32>(X - Eye.X), static_cast<f32>(Y - Eye.Y), static_cast<f32>(Z - Eye.Z)}
        )
    );
    Session.Step(1);
    const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(FindPlayerCharacter(World));
    if (Focus == nullptr || World.Resolve(Focus->Focused) != Target) {
        return false;
    }
    PressInteract(Session);
    return true;
}

}  // namespace

TEST_CASE(
    "Horror Sample: the hotel loads with its doors, keys and a player character",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session{MakeSampleConfig()};
    REQUIRE(Session.Initialized);

    const core::Json State = GameState(Session);
    INFO("game state: " << core::ToCompactJsonText(State));
    CHECK(State["Doors"].Size() == 16u);
    const core::Json* Office = FindByName(State["Doors"], "OfficeDoor");
    const core::Json* Kitchen = FindByName(State["Doors"], "KitchenDoor");
    REQUIRE(Office != nullptr);
    REQUIRE(Kitchen != nullptr);
    CHECK((*Office)["RequiredKey"] == "office_key");
    CHECK((*Kitchen)["RequiredKey"] == "access_card");
    CHECK((*Office)["Open"] == false);
    REQUIRE(State["KeyPickups"].Size() == 1u);
    REQUIRE(State["KeyRings"].Size() == 1u);
    CHECK(State["KeyRings"][0]["Keys"].IsEmpty());
    CHECK(Session.Call("world_query", {{"WithComponents", {"Memo"}}})["Entities"].Size() == 3u);
    CHECK(Session.Call("world_query", {{"WithComponents", {"Drawer"}}})["Entities"].Size() == 1u);
    CHECK(Session.Call("world_query", {{"WithComponents", {"ReverbZone"}}})["Entities"].Size() == 12u);
    CHECK(Session.Call("world_query", {{"WithComponents", {"AmbientSound"}}})["Entities"].Size() == 2u);
    Session.Step(30);
    const core::Json Reverb = Session.Engine.GetAudioEngine().Inspect()["EffectsReverb"];
    CHECK(Reverb["DecaySec"].AsF32() == 0.6f);
    CHECK(test::ValueOf(Reverb["WetGain"].AsF32()) == Catch::Approx(0.158489f));
    CHECK(State["State"] == "Title");

    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    REQUIRE(Character.IsValid());
    CHECK(World.TryGet<gameplay::InteractorComponent>(Character) != nullptr);

    u32 ShadowTiles = 0;
    World.Each<world::PointLightComponent>([&](world::EntityId /*Entity*/, const world::PointLightComponent& Light) {
        CHECK(Light.CastShadows);
        ShadowTiles += 6u;
    });
    World.Each<world::SpotLightComponent>([&](world::EntityId /*Entity*/, const world::SpotLightComponent& Light) {
        CHECK(Light.CastShadows);
        ShadowTiles += 1u;
    });
    CHECK(ShadowTiles > 0u);
    CHECK(ShadowTiles <= render::LocalShadowViewCount);
}

TEST_CASE(
    "Horror Sample: an agent walks to the lobby door and opens it with the interact action alone",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session{MakeSampleConfig()};
    REQUIRE(Session.Initialized);
    StartRound(Session);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Door = World.FindEntityByName("LobbyDoor");
    REQUIRE(Door.IsValid());
    const core::Quat ClosedRotation = World.Get<world::TransformComponent>(Door).Rotation;

    Session.Step(40, {{"Keys", {"KeyW"}}});
    Session.Step(20);
    const world::EntityId Character = FindPlayerCharacter(World);
    const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(Character);
    REQUIRE(Focus != nullptr);
    const core::WorldPosition64 Standing = World.Get<world::TransformComponent>(Character).Position;
    INFO(
        "character at x " << Standing.X << ", z " << Standing.Z << ", focusing '"
                          << NameOf(World, World.Resolve(Focus->Focused)) << "'"
    );
    REQUIRE(World.Resolve(Focus->Focused) == Door);
    CHECK(Focus->SelectedAction == "open"_id);
    CHECK(Focus->Prompt == "prompt.open_door");
    Session.Step(1, {{"Actions", {"interact"}}});
    CHECK(SoundsPlaying(Session) == std::vector<std::string>{"game://audio/door_open.wav"});
    Session.Step(60);

    const core::Json After = GameState(Session);
    const core::Json* Opened = FindByName(After["Doors"], "LobbyDoor");
    REQUIRE(Opened != nullptr);
    CHECK((*Opened)["Open"] == true);
    const core::Quat OpenRotation = World.Get<world::TransformComponent>(Door).Rotation;
    CHECK(std::abs(glm::dot(OpenRotation, ClosedRotation)) < 0.9f);
    if (World.Resolve(Focus->Focused) == Door) {
        CHECK(Focus->SelectedAction == "close"_id);
        CHECK(Focus->Prompt == "prompt.close_door");
    }
}

TEST_CASE(
    "Horror Sample: the office stays locked until the agent brings the office key from the bar",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session{MakeSampleConfig()};
    REQUIRE(Session.Initialized);
    StartRound(Session);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId OfficeDoor = World.FindEntityByName("OfficeDoor");
    const world::EntityId KeyItem = World.FindEntityByName("OfficeKeyItem");
    REQUIRE(Character.IsValid());
    REQUIRE(OfficeDoor.IsValid());
    REQUIRE(KeyItem.IsValid());

    REQUIRE(StandAndAimAt(Session, Character, -9.0, -4.9, OfficeDoor));
    CHECK(World.Get<gameplay::InteractorRuntimeComponent>(Character).Prompt == "prompt.open_door");
    Session.Step(1, {{"Actions", {"interact"}}});
    CHECK(SoundsPlaying(Session) == std::vector<std::string>{"game://audio/door_locked.wav"});
    Session.Step(60);
    CHECK_FALSE(World.Get<DoorComponent>(OfficeDoor).Open);

    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    PressInteract(Session);
    CHECK_FALSE(World.IsAlive(KeyItem));
    const auto* Ring = World.TryGet<KeyRingComponent>(Character);
    REQUIRE(Ring != nullptr);
    CHECK(games::horror_sample::HasKey(*Ring, "office_key"_id));

    REQUIRE(StandAndAimAt(Session, Character, -9.0, -4.9, OfficeDoor));
    CHECK(World.Get<gameplay::InteractorRuntimeComponent>(Character).Prompt == "prompt.unlock_door");
    PressInteract(Session);
    const auto* Door = World.TryGet<DoorComponent>(OfficeDoor);
    CHECK(Door->Open);
    CHECK(Door->Unlocked);
}

TEST_CASE(
    "Horror Sample: the first key brings the chaser and saves a checkpoint; a catch ends the round and loads it",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session{MakeSampleConfig()};
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId KeyItem = World.FindEntityByName("OfficeKeyItem");
    CHECK(GameStateName(Session) == "Title");
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    StartRound(Session);
    CHECK(GameStateName(Session) == "Playing");
    CHECK(World.IsAlive(KeyItem));
    CHECK(GameState(Session)["Chasers"].IsEmpty());

    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    PressInteract(Session);
    const core::Json WithKey = GameState(Session);
    INFO("game state: " << core::ToCompactJsonText(WithKey));
    REQUIRE(WithKey["Chasers"].Size() == 1u);
    const world::EntityId Chaser = World.FindEntityByName("Chaser");
    REQUIRE(Chaser.IsValid());
    const core::WorldPosition64 ChaserStart = World.Get<world::TransformComponent>(Chaser).Position;
    World.SendRequest(
        physics::TeleportRequest{
            .Target = World.MakeRef(Character),
            .Position = {ChaserStart.X, 0.0, ChaserStart.Z - 4.0}
        }
    );
    bool HeardFootstep = false;
    for (i32 Frame = 0; Frame < 90 && !HeardFootstep; ++Frame) {
        Session.Step(1);
        HeardFootstep = std::ranges::any_of(SoundsPlaying(Session), [](const std::string& Name) {
            return Name.starts_with("game://audio/footstep_");
        });
    }
    CHECK(HeardFootstep);

    const auto& ChaserPlace = World.Get<world::TransformComponent>(Chaser);
    const core::WorldPosition64 InFront = ChaserPlace.Position.Translated(core::DVec3{ChaserPlace.GetForward()});
    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {InFront.X, 0.0, InFront.Z}}
    );
    Session.Step(2);
    CHECK(GameStateName(Session) == "Caught");
    CHECK(
        World.Get<navigation::NavigationAgentRuntimeComponent>(Chaser).Status == navigation::NavigationAgentStatus::Idle
    );
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Chaser).MoveInput == core::Vec2{0.0f, 0.0f});
    Session.Step(150);
    const core::Json Restarted = GameState(Session);
    INFO("game state after the restart: " << core::ToCompactJsonText(Restarted));
    CHECK(Restarted["State"] == "Playing");
    CHECK(Restarted["Chasers"].Size() == 1u);
    CHECK(Restarted["KeyPickups"].IsEmpty());
    REQUIRE(Restarted["KeyRings"].Size() == 1u);
    CHECK(Restarted["KeyRings"][0]["Keys"] == core::Json::MakeArray({"office_key"}));
    const core::WorldPosition64 Back = World.Get<world::TransformComponent>(FindPlayerCharacter(World)).Position;
    CHECK(Back.DistanceTo(core::WorldPosition64{0.0, Back.Y, 0.4}) < 0.5);
}

namespace {

[[nodiscard]] plana::world::EntityId BringChaser(SampleSession& Session) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId KeyItem = World.FindEntityByName("OfficeKeyItem");
    StartRound(Session);
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    PressInteract(Session);
    const world::EntityId Chaser = World.FindEntityByName("Chaser");
    REQUIRE(Chaser.IsValid());
    return Chaser;
}

[[nodiscard]] plana::world::EntityId ChaserControllerOf(plana::world::World& World, plana::world::EntityId Chaser) {
    plana::world::EntityId Found{};
    World.Each<plana::ai::AiControllerComponent>([&](plana::world::EntityId Controller,
                                                     const plana::ai::AiControllerComponent& Steers) {
        if (World.Resolve(Steers.Controlled) == Chaser) {
            Found = Controller;
        }
    });
    REQUIRE(Found.IsValid());
    return Found;
}

[[nodiscard]] plana::core::StringId ChaserStateName(plana::world::World& World, plana::world::EntityId Chaser) {
    const auto* Behavior = World.TryGet<plana::ai::BehaviorRuntimeComponent>(ChaserControllerOf(World, Chaser));
    REQUIRE(Behavior != nullptr);
    return Behavior->State;
}

[[nodiscard]] plana::core::WorldPosition64 PositionOf(plana::world::World& World, plana::world::EntityId Entity) {
    const auto* Transform = World.TryGet<plana::world::TransformComponent>(Entity);
    REQUIRE(Transform != nullptr);
    return Transform->Position;
}

[[nodiscard]] bool StepUntilState(
    SampleSession& Session,
    plana::world::EntityId Chaser,
    plana::core::StringId State,
    plana::i32 Frames
) {
    for (plana::i32 Frame = 0; Frame < Frames; ++Frame) {
        if (ChaserStateName(Session.Engine.GetWorld(), Chaser) == State) {
            return true;
        }
        Session.Step(1);
    }
    return ChaserStateName(Session.Engine.GetWorld(), Chaser) == State;
}

}  // namespace

namespace {

[[nodiscard]] plana::core::WorldPosition64 DoorPanelCenter(plana::world::World& World, plana::world::EntityId Door) {
    const auto* Place = World.TryGet<plana::world::GlobalTransformComponent>(Door);
    REQUIRE(Place != nullptr);
    return Place->Position.Translated(plana::core::DVec3{Place->Rotation * plana::core::Vec3{0.5f, 1.05f, 0.0f}});
}

[[nodiscard]] bool UseDoor(SampleSession& Session, plana::world::EntityId Door) {
    const plana::core::WorldPosition64 Panel = DoorPanelCenter(Session.Engine.GetWorld(), Door);
    return UseAt(Session, Door, Panel.X, Panel.Y, Panel.Z);
}

[[nodiscard]] bool IsDoorOpen(plana::world::World& World, plana::world::EntityId Door) {
    const auto* State = World.TryGet<plana::games::horror_sample::DoorComponent>(Door);
    REQUIRE(State != nullptr);
    return State->Open;
}

constexpr plana::f64 WardrobeX = 15.0;
constexpr plana::f64 WardrobeInsideZ = 9.4;
constexpr plana::f64 WardrobeFrontZ = 7.8;

}  // namespace

namespace {

struct ChaserFrame {
    plana::core::WorldPosition64 Position{};
    plana::core::Quat Rotation{};
    plana::core::StringId State;
    plana::f32 StateSec = 0.0f;
    plana::f32 SinceSeenSec = 0.0f;
    plana::core::WorldPosition64 LastKnownPosition{};

    bool operator==(const ChaserFrame&) const = default;
};

[[nodiscard]] std::vector<ChaserFrame> RecordChaser(plana::u32 WorkerThreads) {
    using namespace plana;
    runtime::RuntimeConfig Config = MakeSampleConfig();
    Config.WorkerThreads = WorkerThreads;
    SampleSession Session{Config};
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Chaser = BringChaser(Session);
    const world::EntityId Controller = ChaserControllerOf(World, Chaser);
    std::vector<ChaserFrame> Frames;
    Frames.reserve(1000);
    for (i32 Frame = 0; Frame < 1000; ++Frame) {
        const bool InCorridor = Frame >= 300 && Frame < 330;
        if (Frame == 0 || Frame == 300 || Frame == 330) {
            const core::WorldPosition64 Place =
                InCorridor ? core::WorldPosition64{5.0, 0.0, -5.0} : core::WorldPosition64{0.0, 0.0, 8.5};
            World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = Place});
        }
        Session.Step(1);
        const auto& Place = World.Get<world::TransformComponent>(Chaser);
        const auto& Behavior = World.Get<ai::BehaviorRuntimeComponent>(Controller);
        Frames.push_back({
            .Position = Place.Position,
            .Rotation = Place.Rotation,
            .State = Behavior.State,
            .StateSec = Behavior.StateSec,
            .SinceSeenSec = Behavior.SinceSeenSec,
            .LastKnownPosition = World.Get<games::horror_sample::ChaserComponent>(Controller).LastKnownPosition,
        });
    }
    return Frames;
}

[[nodiscard]] plana::i32 FirstDifference(const std::vector<ChaserFrame>& A, const std::vector<ChaserFrame>& B) {
    REQUIRE(A.size() == B.size());
    for (plana::usize Frame = 0; Frame < A.size(); ++Frame) {
        if (!(A[Frame] == B[Frame])) {
            return static_cast<plana::i32>(Frame);
        }
    }
    return -1;
}

}  // namespace

TEST_CASE(
    "Horror Sample: the HUD shows the focused prompt over its object, a read memo while it is looked at, and the keys "
    "carried",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    using games::horror_sample::HorrorHudResource;
    SampleSession Session{MakeSampleConfig()};
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const auto Hud = [&]() -> const HorrorHudResource& {
        const auto* Found = World.TryGetResource<HorrorHudResource>();
        REQUIRE(Found != nullptr);
        return *Found;
    };
    const world::EntityId Memo = World.FindEntityByName("FrontDeskMemoItem");
    REQUIRE(Memo.IsValid());
    StartRound(Session);
    CHECK_FALSE(Hud().PromptShown);
    CHECK(Hud().Keys.empty());

    REQUIRE(RunTo(Session, 3.0, 7.4));
    const core::WorldPosition64 Eye = CameraView(World).Position;
    Session.Step(
        1,
        LookToward(
            World,
            core::Vec3{static_cast<f32>(3.0 - Eye.X), static_cast<f32>(0.83 - Eye.Y), static_cast<f32>(8.5 - Eye.Z)}
        )
    );
    Session.Step(1);
    CHECK(Hud().PromptShown);
    CHECK(Hud().Prompt == "prompt.read_memo");
    CHECK(Hud().PromptPosition.DistanceTo(core::WorldPosition64{3.0, 0.83, 8.5}) < 0.1);
    CHECK_FALSE(Hud().MemoShown);

    PressInteract(Session);
    CHECK(Hud().MemoShown);
    CHECK(Hud().MemoText == "memo.front_desk_note");
    CHECK_FALSE(Hud().PromptShown);

    Session.Step(1, LookToward(World, core::Vec3{0.0f, 0.0f, -1.0f}));
    Session.Step(1);
    CHECK_FALSE(Hud().MemoShown);

    const world::EntityId Character = FindPlayerCharacter(World);
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, World.FindEntityByName("OfficeKeyItem")));
    PressInteract(Session);
    CHECK(Hud().Keys == std::vector<std::string>{"item.office_key"});
}

TEST_CASE(
    "Horror Sample: the title, HUD, caught and escaped screens open with their states, and the ending goes back to the "
    "title",
    "[horror_sample][game_project][ui]"
) {
    using namespace plana;
    using games::horror_sample::HorrorState;
    const test::ScopedConsoleSilence ConsoleSilence;
    games::horror_sample::HorrorSampleModule Module;
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-horror-screens", "game://scenes/horror_sample.scene.json", 640, 360);
    Config.WorkerThreads = 2;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the Horror Sample screen test");
    }
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(2) == 2u);
    REQUIRE(Engine.TryGetUi() != nullptr);
    world::World& UiEntities = Engine.TryGetUi()->GetWorld();
    const auto ShownText = [&](const char* Name) {
        const auto* Text = UiEntities.TryGet<ui::TextRuntimeComponent>(UiEntities.FindEntityByName(Name));
        REQUIRE(Text != nullptr);
        return Text->String;
    };
    const auto ShownImage = [&](const char* Name) {
        const auto* Image = UiEntities.TryGet<ui::ImageNodeComponent>(UiEntities.FindEntityByName(Name));
        REQUIRE(Image != nullptr);
        return Image->Image;
    };
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/title.ui.json"});
    CHECK(ShownText("title_heading") == "불 꺼진 호텔");
    CHECK(ShownText("howto_heading") == "조작법");
    CHECK(ShownText("title_hint_start") == "시작");
    CHECK(ShownImage("title_hint_start_key") == "engine://ui/input_prompts/keyboard/e.png");
    CHECK(ShownImage("title_hint_settings_key") == "engine://ui/input_prompts/keyboard/escape.png");

    const auto Enter = [&](HorrorState State) {
        Engine.GetWorld().SendRequest(gameplay::ChangeGameState(State));
        REQUIRE(Engine.StepFrames(2) == 2u);
    };
    Enter(HorrorState::Playing);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/hud.ui.json"});
    CHECK(ShownText("keys_heading") == "가진 것");
    const auto* Prompt = UiEntities.TryGet<ui::NodeRuntimeComponent>(UiEntities.FindEntityByName("prompt"));
    REQUIRE(Prompt != nullptr);
    CHECK_FALSE(Prompt->Shown);

    Enter(HorrorState::Caught);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/caught.ui.json"});
    CHECK(ShownText("caught_heading") == "잡혔습니다");
    Enter(HorrorState::Escaped);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/escaped.ui.json"});
    CHECK(ShownText("ending_skip_text") == "건너뛰기");
    CHECK(ShownImage("ending_skip_key") == "engine://ui/input_prompts/keyboard/backspace.png");

    // The ending video's end (or Esc) sends horror.ending_done, which loads the scene again at the title.
    Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "horror.ending_done"_id});
    REQUIRE(Engine.StepFrames(4) == 4u);
    const auto* State = std::as_const(Engine.GetWorld()).TryGetResource<gameplay::GameStateResource>();
    REQUIRE(State != nullptr);
    CHECK(State->IsIn(HorrorState::Title));
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/title.ui.json"});

    // A new level made in the Editor while this game is loaded.
    Engine.GetWorld().SendRequest(gameplay::ChangeGameState(HorrorState::Playing));
    REQUIRE(Engine.StepFrame());
    Engine.ClearWorldScene("empty");
    CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
    REQUIRE(Engine.StepFrames(4) == 4u);
    CHECK(State->Current.IsEmpty());
    CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
    Engine.Shutdown();
}

TEST_CASE(
    "Horror Sample: the dark lobby under the flashlight matches its golden image",
    "[horror_sample][game_project][golden]"
) {
    using namespace plana;
    using games::horror_sample::HorrorState;
    const test::ScopedConsoleSilence ConsoleSilence;
    games::horror_sample::HorrorSampleModule Module;
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-horror-golden", "game://scenes/horror_sample.scene.json", 320, 240);
    Config.WorkerThreads = 2;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the Horror Sample golden image");
    }
    test::TurnOffAntiAliasingForGolden(Engine);
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    World.SendRequest(gameplay::ChangeGameState(HorrorState::Playing));
    REQUIRE(Engine.StepFrames(2) == 2u);
    const world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    REQUIRE(Camera.IsValid());
    World.SendRequest(
        gameplay::CameraAimRequest{
            .Camera = World.MakeRef(Camera),
            .YawDeg = core::Degrees{-80.0f},
            .PitchDeg = core::Degrees{-15.0f},
        }
    );
    REQUIRE(Engine.StepFrames(30) == 30u);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    test::CheckGoldenImage(
        "horror_lobby_flashlight_320x240.png",
        Captured,
        TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer
    );
    const rhi::ValidationStats Validation = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    Engine.Shutdown();
}
