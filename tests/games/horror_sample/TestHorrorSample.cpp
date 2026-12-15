#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/games/horror_sample/Chaser.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Drawers.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Hiding.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Memos.h"
#include "plana/games/horror_sample/Noises.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/render/ShaderInterop.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using plana::games::horror_sample::DoorComponent;
using plana::games::horror_sample::KeyRingComponent;

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(
    plana::gameplay::IGameModule& Module,
    plana::u32 WorkerThreads
) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-horror-sample";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/horror_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = WorkerThreads;
    Config.GameModule = &Module;
    return Config;
}

class SampleSession {
public:
    explicit SampleSession(plana::u32 WorkerThreads = 2) {
        PreviousConsole = plana::core::Logger::IsConsoleEnabled();
        plana::core::Logger::SetConsoleEnabled(false);
        Initialized = Engine.Initialize(MakeSampleConfig(Module, WorkerThreads)).has_value();
        if (Initialized) {
            plana::test::StepJoinTick(Engine);
            Dispatcher.emplace(Engine);
        }
    }
    ~SampleSession() {
        Dispatcher.reset();
        Engine.Shutdown();
        plana::core::Logger::SetConsoleEnabled(PreviousConsole);
    }
    SampleSession(const SampleSession&) = delete;
    SampleSession& operator=(const SampleSession&) = delete;

    [[nodiscard]] plana::core::Json Call(const char* Method, const plana::core::Json& Params) {
        // Every test REQUIREs Initialized first, which also makes the dispatcher.
        if (!Dispatcher.has_value()) {
            return plana::core::Json::MakeObject();
        }
        plana::core::Json Response = Dispatcher->ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", Params},
        });
        INFO(Method << " answered " << plana::core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        return Response["result"];
    }

    // One sim_step of Frames frames, every frame with the same input (an empty object = no input).
    void Step(plana::i32 Frames, const plana::core::Json& Input = plana::core::Json::MakeObject()) {
        plana::core::Json Repeated = Input;
        Repeated["repeat"] = Frames;
        (void)Call("sim_step", {{"frames", Frames}, {"inputs", plana::core::Json::MakeArray({Repeated})}});
    }

    // The scene opens on the title: any "interact" press starts the round.
    void StartRound() {
        Step(1, {{"actions", {"interact"}}});
        Step(1);
    }

    // The game state and the horror components' values, read with world_query as an agent reads them.
    [[nodiscard]] plana::core::Json GameState() {
        using plana::core::Json;
        const auto Entities = [this](const char* Component) {
            return Call("world_query", {{"with_components", Json::MakeArray({Component})}})["entities"];
        };
        Json Chasers = Json::MakeArray();
        const Json ChaserEntities = Entities("Chaser");
        for (const Json& Entity : ChaserEntities.Elements()) {
            Chasers.PushBack(
                {{"name", Entity["name"]}, {"controlled", Entity["components"]["AiController"]["controlled"]}}
            );
        }
        Json Rings = Json::MakeArray();
        const Json RingEntities = Entities("KeyRing");
        for (const Json& Entity : RingEntities.Elements()) {
            Rings.PushBack({{"name", Entity["name"]}, {"keys", Entity["components"]["KeyRing"]["keys"]}});
        }
        Json Doors = Json::MakeArray();
        const Json DoorEntities = Entities("Door");
        for (const Json& Entity : DoorEntities.Elements()) {
            const Json& Door = Entity["components"]["Door"];
            Doors.PushBack({
                {"name", Entity["name"]},
                {"required_key", Door["required_key"]},
                {"unlocked", Door["unlocked"]},
                {"open", Door["open"]},
            });
        }
        Json Pickups = Json::MakeArray();
        const Json PickupEntities = Entities("KeyPickup");
        for (const Json& Entity : PickupEntities.Elements()) {
            Pickups.PushBack({{"name", Entity["name"]}, {"key", Entity["components"]["KeyPickup"]["key"]}});
        }
        return Json{
            {"state", Call("engine_state", {{"subsystem", "game"}})["game_state"]},
            {"chasers", std::move(Chasers)},
            {"key_rings", std::move(Rings)},
            {"doors", std::move(Doors)},
            {"key_pickups", std::move(Pickups)},
        };
    }

    plana::games::horror_sample::HorrorSampleModule Module;
    plana::runtime::Runtime Engine;
    bool Initialized = false;

private:
    bool PreviousConsole = false;
    std::optional<plana::agent::AgentDispatcher> Dispatcher;
};

// The entity's Name, or "" for none (for messages).
[[nodiscard]] std::string NameOf(const plana::world::World& World, plana::world::EntityId Entity) {
    if (!Entity.IsValid() || !World.IsAlive(Entity)) {
        return {};
    }
    const auto* Name = World.TryGet<plana::world::NameComponent>(Entity);
    return Name != nullptr ? Name->Name : std::string{};
}

[[nodiscard]] const plana::core::Json* FindByName(const plana::core::Json& List, const std::string& Name) {
    for (const plana::core::Json& Item : List.Elements()) {
        if (Item["name"] == Name) {
            return &Item;
        }
    }
    return nullptr;
}

// The character the joined player steers.
[[nodiscard]] plana::world::EntityId FindPlayerCharacter(plana::world::World& World) {
    plana::world::EntityId Character{};
    World.Each<plana::gameplay::PlayerComponent>([&](plana::world::EntityId /*Entity*/,
                                                     const plana::gameplay::PlayerComponent& Player) {
        Character = World.Resolve(Player.Controlled);
    });
    return Character;
}

// Puts the character at (X, 0, Z) with the camera level again, then tilts the view down a degree a frame (as a player
// moving the mouse would) until the interactor focuses Target; false when it never does.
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
    // Level the view: the pitch clamps at its limit, so a long look up always ends at the top, then come down to level.
    Session.Step(1, {{"look_delta", {0.0, -200.0 / SensitivityDegPerUnit}}});
    Session.Step(1);
    for (i32 Degree = 0; Degree < 180; ++Degree) {
        const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(Character);
        REQUIRE(Focus != nullptr);
        if (World.Resolve(Focus->Focused) == Target) {
            return true;
        }
        Session.Step(1, {{"look_delta", {0.0, 1.0 / SensitivityDegPerUnit}}});
    }
    return false;
}

void PressInteract(SampleSession& Session) {
    Session.Step(1, {{"actions", {"interact"}}});
    // The door swings for its move duration (0.8 s).
    Session.Step(60);
}

// The sound files playing now, as the audio engine reports them.
[[nodiscard]] std::vector<std::string> SoundsPlaying(SampleSession& Session) {
    std::vector<std::string> Names;
    for (const plana::core::Json& Stream : Session.Engine.GetAudioEngine().Inspect()["streams"].Elements()) {
        const std::string* Name = Stream["name"].AsString();
        Names.push_back(Name != nullptr ? *Name : std::string{});
    }
    return Names;
}

// The active player camera's view, as an agent observes it.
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

// The look_delta that turns the camera to look along Direction (yaw and pitch both), as a mouse move would.
[[nodiscard]] plana::core::Json LookToward(plana::world::World& World, const plana::core::Vec3& Direction) {
    using namespace plana;
    const core::Vec3 Forward = CameraView(World).GetForward();
    const core::Vec3 Wanted = glm::normalize(Direction);
    const f32 TurnDeg =
        core::ToDegrees(core::WrapSigned(core::Radians{core::YawOf(Wanted) - core::YawOf(Forward)})).Value;
    const f32 DownDeg = core::ToDegrees(core::Radians{std::asin(-Wanted.y) - std::asin(-Forward.y)}).Value;
    const f32 Units = LookUnitsPerDeg(World);
    // A positive x turns right (the yaw goes down); a positive y looks down.
    return core::Json{{"look_delta", {-TurnDeg * Units, DownDeg * Units}}};
}

// Runs (sprint held) to (X, Z) on the ground, turning toward it every few frames; false when it does not get there
// (or the round ends on the way).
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
        Session.Step(Frames, {{"keys", {"KeyW", "LeftShift"}}});
    }
    return false;
}

// Looks at (X, Y, Z) and presses interact when the interactor focuses Target; false when it does not.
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

TEST_CASE("Horror Sample: a key goes on the ring once and opens only its own locked door", "[horror_sample]") {
    using namespace plana;
    using namespace plana::games::horror_sample;

    KeyRingComponent Ring{};
    AddKey(Ring, "office_key"_id);
    AddKey(Ring, "office_key"_id);
    CHECK(Ring.Keys.size() == 1u);
    CHECK(HasKey(Ring, "office_key"_id));
    CHECK_FALSE(HasKey(Ring, "access_card"_id));

    // A door without a lock opens and closes for anyone.
    DoorComponent Plain{};
    const KeyRingComponent NoKeys{};
    CHECK(OperateDoor(Plain, NoKeys));
    CHECK(Plain.Open);
    CHECK(OperateDoor(Plain, NoKeys));
    CHECK_FALSE(Plain.Open);
    CHECK_FALSE(Plain.Unlocked);

    // A locked door refuses a user without its key, and a key of another door.
    DoorComponent Kitchen{.RequiredKey = "access_card"_id};
    CHECK_FALSE(CanOperateDoor(Kitchen, NoKeys));
    CHECK_FALSE(OperateDoor(Kitchen, Ring));
    CHECK_FALSE(Kitchen.Open);
    CHECK_FALSE(Kitchen.Unlocked);

    // Its key opens it, and once opened it stays unlocked for everyone.
    DoorComponent Office{.RequiredKey = "office_key"_id};
    CHECK(OperateDoor(Office, Ring));
    CHECK(Office.Open);
    CHECK(Office.Unlocked);
    CHECK(OperateDoor(Office, NoKeys));
    CHECK_FALSE(Office.Open);
}

TEST_CASE(
    "Horror Sample: the hotel loads with its doors, keys and a player character",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);

    const core::Json State = Session.GameState();
    INFO("game state: " << core::ToCompactJsonText(State));
    // One door per room (11), the loading dock's and the four wardrobes'.
    CHECK(State["doors"].Size() == 16u);
    const core::Json* Office = FindByName(State["doors"], "OfficeDoor");
    const core::Json* Kitchen = FindByName(State["doors"], "KitchenDoor");
    REQUIRE(Office != nullptr);
    REQUIRE(Kitchen != nullptr);
    CHECK((*Office)["required_key"] == "office_key");
    CHECK((*Kitchen)["required_key"] == "access_card");
    CHECK((*Office)["open"] == false);
    // The office key lies on the bar; the access card is still in the office desk's drawer.
    REQUIRE(State["key_pickups"].Size() == 1u);
    REQUIRE(State["key_rings"].Size() == 1u);
    CHECK(State["key_rings"][0]["keys"].IsEmpty());
    CHECK(Session.Call("world_query", {{"with_components", {"Memo"}}})["entities"].Size() == 3u);
    CHECK(Session.Call("world_query", {{"with_components", {"Drawer"}}})["entities"].Size() == 1u);
    // Every room rings (11 rooms and the corridor), the kitchen fridge hums and a pipe drips in the laundry.
    CHECK(Session.Call("world_query", {{"with_components", {"ReverbZone"}}})["entities"].Size() == 12u);
    CHECK(Session.Call("world_query", {{"with_components", {"AmbientSound"}}})["entities"].Size() == 2u);
    // The player starts in the lobby, which rings as a small room.
    Session.Step(30);
    const core::Json Reverb = Session.Engine.GetAudioEngine().Inspect()["effects_reverb"];
    CHECK(Reverb["decay_sec"].AsF32() == 0.6f);
    CHECK(Reverb["wet_gain"].AsF32().value_or(0.0f) == Catch::Approx(0.158489f));
    // It opens on the title.
    CHECK(State["state"] == "Title");

    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    REQUIRE(Character.IsValid());
    CHECK(World.TryGet<gameplay::InteractorComponent>(Character) != nullptr);

    // Lights stop at the walls: every light casts shadows, and all their shadow tiles fit in one frame.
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
    CHECK(ShadowTiles <= render::interop::LocalShadowViewCount);
}

TEST_CASE(
    "Horror Sample: an agent walks to the lobby door and opens it with the interact action alone",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    Session.StartRound();
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Door = World.FindEntityByName("LobbyDoor");
    REQUIRE(Door.IsValid());
    const core::Quat ClosedRotation = World.Get<world::TransformComponent>(Door).Rotation;

    // The player starts in the lobby facing the door 3 m ahead: walk up to it, then use it.
    Session.Step(40, {{"keys", {"KeyW"}}});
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
    CHECK(Focus->Prompt == "prompt.door");
    // The door creaks open where it stands.
    Session.Step(1, {{"actions", {"interact"}}});
    CHECK(SoundsPlaying(Session) == std::vector<std::string>{"game://audio/door_open.wav"});
    Session.Step(60);

    const core::Json After = Session.GameState();
    const core::Json* Opened = FindByName(After["doors"], "LobbyDoor");
    REQUIRE(Opened != nullptr);
    CHECK((*Opened)["open"] == true);
    const core::Quat OpenRotation = World.Get<world::TransformComponent>(Door).Rotation;
    CHECK(std::abs(glm::dot(OpenRotation, ClosedRotation)) < 0.9f);
}

TEST_CASE(
    "Horror Sample: the office stays locked until the agent brings the office key from the bar",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    Session.StartRound();
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId OfficeDoor = World.FindEntityByName("OfficeDoor");
    const world::EntityId KeyItem = World.FindEntityByName("OfficeKeyItem");
    REQUIRE(Character.IsValid());
    REQUIRE(OfficeDoor.IsValid());
    REQUIRE(KeyItem.IsValid());

    // In the north corridor in front of the office: the door does not open without the key.
    REQUIRE(StandAndAimAt(Session, Character, -9.0, -4.9, OfficeDoor));
    PressInteract(Session);
    CHECK_FALSE(World.Get<DoorComponent>(OfficeDoor).Open);

    // In the bar, south of the counter: the key on it goes on the ring and leaves the counter.
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    PressInteract(Session);
    CHECK_FALSE(World.IsAlive(KeyItem));
    const auto* Ring = World.TryGet<KeyRingComponent>(Character);
    REQUIRE(Ring != nullptr);
    CHECK(games::horror_sample::HasKey(*Ring, "office_key"_id));

    // Back at the office: now it opens.
    REQUIRE(StandAndAimAt(Session, Character, -9.0, -4.9, OfficeDoor));
    PressInteract(Session);
    const auto* Door = World.TryGet<DoorComponent>(OfficeDoor);
    CHECK(Door->Open);
    CHECK(Door->Unlocked);
}

TEST_CASE(
    "Horror Sample: a drawer shows its contents on its first opening only; a memo is logged once",
    "[horror_sample]"
) {
    using namespace plana;
    using namespace plana::games::horror_sample;

    DrawerComponent Drawer{};
    CHECK(OperateDrawer(Drawer));
    CHECK(Drawer.Open);
    CHECK(Drawer.Emptied);
    CHECK_FALSE(OperateDrawer(Drawer));
    CHECK_FALSE(Drawer.Open);
    CHECK_FALSE(OperateDrawer(Drawer));
    CHECK(Drawer.Open);

    MemoLogComponent Log{};
    CHECK(AddMemo(Log, "kitchen_note"_id));
    CHECK_FALSE(AddMemo(Log, "kitchen_note"_id));
    CHECK(AddMemo(Log, "night_manager_note"_id));
    CHECK(Log.Read == std::vector<core::StringId>{"kitchen_note"_id, "night_manager_note"_id});
}

TEST_CASE(
    "Horror Sample: the chaser's state sets its pace, running is heard, it catches what it sees within reach and opens "
    "a hiding spot only while it hunts",
    "[horror_sample]"
) {
    using namespace plana;
    using namespace plana::games::horror_sample;

    CHECK(ChaserStateOf("chase"_id) == ChaserState::Chase);
    CHECK(ChaserStateOf("search"_id) == ChaserState::Search);
    CHECK(ChaserStateOf("patrol"_id) == ChaserState::Patrol);
    // Before its first tick (no state yet) it patrols.
    CHECK(ChaserStateOf(core::StringId{}) == ChaserState::Patrol);

    const ChaserComponent Chaser{};
    CHECK(ChaserSpeedMps(Chaser, ChaserState::Chase) == 1.9f);
    CHECK(ChaserSpeedMps(Chaser, ChaserState::Patrol) == 1.2f);
    CHECK(ChaserSpeedMps(Chaser, ChaserState::Search) == 1.2f);

    // Running is heard; a walk (2 m/s) is not.
    const RunningNoiseComponent Running{};
    CHECK_FALSE(IsHeardRunning(Running, 2.0f));
    CHECK(IsHeardRunning(Running, 3.0f));
    CHECK(IsHeardRunning(Running, 4.5f));

    CHECK(IsCatching(Chaser, {0.0, 0.0, 0.0}, {1.1, 0.0, 0.0}, true));
    CHECK(IsCatching(Chaser, {0.0, 0.0, 0.0}, {0.0, 1.7, 1.2}, true));  // Height does not count.
    CHECK_FALSE(IsCatching(Chaser, {0.0, 0.0, 0.0}, {1.0, 0.0, 0.7}, true));
    // Unseen (behind a wall or a shut wardrobe door), the player is safe however close.
    CHECK_FALSE(IsCatching(Chaser, {0.0, 0.0, 0.0}, {0.5, 0.0, 0.0}, false));

    // A chaser that saw the player hide opens the spot within reach while it chases or searches, never on patrol.
    const HidingSpotComponent Spot{};
    CHECK(OpensHidingSpot(Spot, ChaserState::Chase, 2.2));
    CHECK(OpensHidingSpot(Spot, ChaserState::Search, 0.4));
    CHECK_FALSE(OpensHidingSpot(Spot, ChaserState::Chase, 2.3));
    CHECK_FALSE(OpensHidingSpot(Spot, ChaserState::Patrol, 0.4));
}

TEST_CASE("Horror Sample: reach holds at its edge and away from the origin", "[horror_sample]") {
    using namespace plana;
    using namespace plana::games::horror_sample;

    // Exactly at reach (a 3-4-5 triangle) still catches.
    const ChaserComponent Chaser{.CatchDistanceM = 5.0f};
    CHECK(IsCatching(Chaser, {1.0, 0.0, 1.0}, {4.0, 0.0, 5.0}, true));
    CHECK_FALSE(IsCatching(Chaser, {1.0, 0.0, 1.0}, {4.0, 0.0, 5.5}, true));
}

TEST_CASE(
    "Horror Sample: the first key brings the chaser, its catch ends the round and the scene starts again",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId KeyItem = World.FindEntityByName("OfficeKeyItem");
    // On the title nothing is used: a press only starts the round.
    CHECK(Session.GameState()["state"] == "Title");
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    Session.StartRound();
    CHECK(Session.GameState()["state"] == "Playing");
    CHECK(World.IsAlive(KeyItem));
    CHECK(Session.GameState()["chasers"].IsEmpty());

    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    PressInteract(Session);
    const core::Json WithKey = Session.GameState();
    INFO("game state: " << core::ToCompactJsonText(WithKey));
    REQUIRE(WithKey["chasers"].Size() == 1u);
    // The chaser is heard walking: a footstep (its walk animation's notify through its FootstepSound) within its first
    // steps. The player stands down the east corridor from it, so its way is open.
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

    // Put the player in the chaser's reach, a step ahead of it along the corridor where it sees them (it walks the
    // corridor's middle, so a step to the side would be in the wall): the round is caught, and after the pause the
    // scene starts again.
    const auto& ChaserPlace = World.Get<world::TransformComponent>(Chaser);
    const core::WorldPosition64 InFront = ChaserPlace.Position.Translated(core::DVec3{ChaserPlace.GetForward()});
    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {InFront.X, 0.0, InFront.Z}}
    );
    Session.Step(2);
    CHECK(Session.GameState()["state"] == "Caught");
    Session.Step(150);
    const core::Json Restarted = Session.GameState();
    INFO("game state after the restart: " << core::ToCompactJsonText(Restarted));
    CHECK(Restarted["state"] == "Playing");
    CHECK(Restarted["chasers"].IsEmpty());
    CHECK(Restarted["key_pickups"].Size() == 1u);
    REQUIRE(Restarted["key_rings"].Size() == 1u);
    CHECK(Restarted["key_rings"][0]["keys"].IsEmpty());
}

namespace {

// Picks up the office key (the chaser comes at the ChaserStart marker) and returns the chaser.
[[nodiscard]] plana::world::EntityId BringChaser(SampleSession& Session) {
    using namespace plana;
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId KeyItem = World.FindEntityByName("OfficeKeyItem");
    Session.StartRound();
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    PressInteract(Session);
    const world::EntityId Chaser = World.FindEntityByName("Chaser");
    REQUIRE(Chaser.IsValid());
    return Chaser;
}

// The AI controller steering the chaser's body Chaser.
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

// The behavior state of the chaser's controller (game://behaviors/chaser.behavior.json).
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

// Steps Frames frames, one at a time, until the chaser is in State; false when it never is.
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

TEST_CASE(
    "Horror Sample: the chaser patrols, chases what it sees, searches where it lost it and patrols again",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Chaser = BringChaser(Session);
    // The player waits in the lobby, out of sight behind its closed door.
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {0.0, 0.0, 8.5}});

    // It walks up the east corridor to its first patrol stop (13, -5), the one nearest to where it appears.
    Session.Step(60);
    CHECK(ChaserStateName(World, Chaser) == "patrol"_id);
    const core::WorldPosition64 Start = PositionOf(World, Chaser);
    Session.Step(180);
    CHECK(ChaserStateName(World, Chaser) == "patrol"_id);
    const core::WorldPosition64 Patrolling = PositionOf(World, Chaser);
    INFO("from " << Start.X << ", " << Start.Z << " to " << Patrolling.X << ", " << Patrolling.Z);
    // Past the corner, it turns west along the north corridor toward the next stop (-13, -5).
    CHECK(Patrolling.Z < -4.0);
    CHECK(Patrolling.X < Start.X);

    // The player steps into the corridor in front of it: it chases.
    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {Patrolling.X - 5.0, 0.0, -5.0}}
    );
    REQUIRE(StepUntilState(Session, Chaser, "chase"_id, 5));
    // And back into the lobby before it gets there: it keeps going where it saw the player for 8 s, then searches.
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {0.0, 0.0, 8.5}});
    Session.Step(2);
    REQUIRE(ChaserStateName(World, Chaser) == "chase"_id);
    Session.Step(7 * 60);
    CHECK(ChaserStateName(World, Chaser) == "chase"_id);
    REQUIRE(StepUntilState(Session, Chaser, "search"_id, 90));
    // It searches there 15 s, then patrols again.
    Session.Step(14 * 60);
    CHECK(ChaserStateName(World, Chaser) == "search"_id);
    REQUIRE(StepUntilState(Session, Chaser, "patrol"_id, 90));
    CHECK(Session.GameState()["state"] == "Playing");
}

TEST_CASE(
    "Horror Sample: the chaser hears the player run behind a door, opens it and gives chase",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Chaser = BringChaser(Session);
    const world::EntityId LaundryDoor = World.FindEntityByName("LaundryDoor");
    REQUIRE(LaundryDoor.IsValid());

    // In the laundry, behind its closed door, the player runs past the chaser on the other side of the wall.
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {15.5, 0.0, -4.0}});
    Session.Step(2);
    REQUIRE(RunTo(Session, 15.5, -2.0));
    INFO("chaser at " << PositionOf(World, Chaser).X << ", " << PositionOf(World, Chaser).Z);
    CHECK(ChaserStateName(World, Chaser) == "search"_id);

    // It walks to the noise: through the laundry door, which it opens, until it sees the player and chases.
    bool DoorOpened = false;
    bool Chased = false;
    for (i32 Frame = 0; Frame < 20 * 60 && !Chased; ++Frame) {
        Session.Step(1);
        const auto* Door = World.TryGet<games::horror_sample::DoorComponent>(LaundryDoor);
        REQUIRE(Door != nullptr);
        DoorOpened = DoorOpened || Door->Open;
        Chased = ChaserStateName(World, Chaser) == "chase"_id || Session.GameState()["state"] == "Caught";
    }
    CHECK(DoorOpened);
    CHECK(Chased);
}

namespace {

// Where the middle of a door's panel is now (open or shut): the door's origin is on its hinge and the panel runs along
// its local +X.
[[nodiscard]] plana::core::WorldPosition64 DoorPanelCenter(plana::world::World& World, plana::world::EntityId Door) {
    const auto* Place = World.TryGet<plana::world::GlobalTransformComponent>(Door);
    REQUIRE(Place != nullptr);
    return Place->Position.Translated(plana::core::DVec3{Place->Rotation * plana::core::Vec3{0.5f, 1.05f, 0.0f}});
}

// Uses the door from where the character stands (the middle of its panel); false when it is not in focus.
[[nodiscard]] bool UseDoor(SampleSession& Session, plana::world::EntityId Door) {
    const plana::core::WorldPosition64 Panel = DoorPanelCenter(Session.Engine.GetWorld(), Door);
    return UseAt(Session, Door, Panel.X, Panel.Y, Panel.Z);
}

[[nodiscard]] bool IsDoorOpen(plana::world::World& World, plana::world::EntityId Door) {
    const auto* State = World.TryGet<plana::games::horror_sample::DoorComponent>(Door);
    REQUIRE(State != nullptr);
    return State->Open;
}

// The wardrobe in guest room 102: its inside (on the floor) and the place in the room in front of its door.
constexpr plana::f64 WardrobeX = 15.0;
constexpr plana::f64 WardrobeInsideZ = 9.4;
constexpr plana::f64 WardrobeFrontZ = 7.8;

}  // namespace

TEST_CASE(
    "Horror Sample: a chaser that saw the player hide in a wardrobe comes back, opens it and catches them",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Chaser = BringChaser(Session);
    const world::EntityId Door = World.FindEntityByName("Wardrobe102Door");
    const world::EntityId Spot = World.FindEntityByName("Wardrobe102Inside");
    REQUIRE(Door.IsValid());
    REQUIRE(Spot.IsValid());

    // The player opens the wardrobe and steps in, its door still open.
    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {WardrobeX, 0.0, WardrobeFrontZ}}
    );
    Session.Step(2);
    REQUIRE(UseDoor(Session, Door));
    REQUIRE(IsDoorOpen(World, Door));
    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {WardrobeX, 0.0, WardrobeInsideZ}}
    );
    // The chaser stands in the room facing +Z and sees the player inside through the open door: the spot remembers it.
    World.SendRequest(
        physics::TeleportRequest{
            .Target = World.MakeRef(Chaser),
            .Position = {17.0, 0.0, 6.6},
            .Rotation = core::Quat{0.0f, 0.0f, 1.0f, 0.0f}
        }
    );
    bool Remembered = false;
    for (i32 Frame = 0; Frame < 10 && !Remembered; ++Frame) {
        Session.Step(1);
        const auto* Hiding = World.TryGet<games::horror_sample::HidingSpotComponent>(Spot);
        REQUIRE(Hiding != nullptr);
        Remembered = World.Resolve(Hiding->SeenInsideBy) == ChaserControllerOf(World, Chaser);
    }
    REQUIRE(Remembered);
    CHECK(ChaserStateName(World, Chaser) == "chase"_id);

    // The player shuts the door from inside before the chaser gets there; it opens the door again and catches them.
    const core::WorldPosition64 Panel = DoorPanelCenter(World, Door);
    const core::WorldPosition64 Eye = CameraView(World).Position;
    Session.Step(
        1,
        LookToward(
            World,
            core::Vec3{
                static_cast<f32>(Panel.X - Eye.X),
                static_cast<f32>(Panel.Y - Eye.Y),
                static_cast<f32>(Panel.Z - Eye.Z)
            }
        )
    );
    Session.Step(1, {{"actions", {"interact"}}});
    REQUIRE_FALSE(IsDoorOpen(World, Door));
    bool Reopened = false;
    bool CaughtBeforeReopened = false;
    bool Caught = false;
    for (i32 Frame = 0; Frame < 20 * 60 && !Caught; ++Frame) {
        Session.Step(1);
        Reopened = Reopened || IsDoorOpen(World, Door);
        Caught = Session.GameState()["state"] == "Caught";
        CaughtBeforeReopened = CaughtBeforeReopened || (Caught && !Reopened);
    }
    INFO("chaser at " << PositionOf(World, Chaser).X << ", " << PositionOf(World, Chaser).Z);
    CHECK(Reopened);
    CHECK(Caught);
    CHECK_FALSE(CaughtBeforeReopened);
}

TEST_CASE(
    "Horror Sample: a chaser that did not see the player hide searches right outside the wardrobe and walks away",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Chaser = BringChaser(Session);
    const world::EntityId Door = World.FindEntityByName("Wardrobe102Door");
    REQUIRE(Door.IsValid());

    // The player is inside the shut wardrobe; the chaser, in the room with its back to it, hears something at the
    // wardrobe's door and searches there.
    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {WardrobeX, 0.0, WardrobeInsideZ}}
    );
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Chaser), .Position = {WardrobeX, 0.0, 6.6}});
    World.SendRequest(ai::NoiseRequest{.Position = {WardrobeX, 1.0, 8.9}, .RangeM = 6.0f});
    REQUIRE(StepUntilState(Session, Chaser, "search"_id, 5));

    // It stands right outside for its whole search, a step from the player, and never opens the door or catches them;
    // then it patrols again.
    f64 NearestM = 100.0;
    for (i32 Frame = 0; Frame < 16 * 60 && ChaserStateName(World, Chaser) == "search"_id; ++Frame) {
        Session.Step(1);
        const core::WorldPosition64 At = PositionOf(World, Chaser);
        NearestM = std::min(NearestM, std::hypot(At.X - WardrobeX, At.Z - WardrobeInsideZ));
        REQUIRE_FALSE(IsDoorOpen(World, Door));
        REQUIRE(Session.GameState()["state"] == "Playing");
    }
    CHECK(NearestM < 2.0);
    CHECK(ChaserStateName(World, Chaser) == "patrol"_id);
}

TEST_CASE(
    "Horror Sample: an agent escapes through the loading dock with sim_step inputs alone",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    Session.StartRound();
    world::World& World = Session.Engine.GetWorld();
    const auto Find = [&World](const char* Name) {
        const world::EntityId Entity = World.FindEntityByName(Name);
        REQUIRE(Entity.IsValid());
        return Entity;
    };

    // Lobby -> corridor.
    REQUIRE(RunTo(Session, 0.0, 7.5));
    REQUIRE(UseAt(Session, Find("LobbyDoor"), 0.0, 1.2, 6.0));
    REQUIRE(RunTo(Session, 0.0, 5.0));
    // West and north round the ring to the bar, for the office key; the chaser comes.
    REQUIRE(RunTo(Session, -13.0, 5.0));
    REQUIRE(RunTo(Session, -13.0, -5.0));
    REQUIRE(RunTo(Session, 0.0, -5.2));
    REQUIRE(UseAt(Session, Find("BarDoor"), 0.0, 1.2, -4.0));
    REQUIRE(RunTo(Session, 0.0, -2.0));
    REQUIRE(UseAt(Session, Find("OfficeKeyItem"), 0.0, 0.85, -1.0));
    CHECK(Session.GameState()["chasers"].Size() == 1u);
    // The office, for the access card.
    REQUIRE(RunTo(Session, 0.0, -5.0));
    REQUIRE(RunTo(Session, -9.0, -5.0));
    REQUIRE(UseAt(Session, Find("OfficeDoor"), -9.0, 1.2, -6.0));
    REQUIRE(RunTo(Session, -9.0, -7.6));
    REQUIRE(RunTo(Session, -12.5, -8.0));
    REQUIRE(UseAt(Session, Find("ManagerMemoItem"), -13.8, 0.83, -8.0));
    // The access card lies in the desk's drawer: pull it out, and the card is there.
    REQUIRE(RunTo(Session, -12.0, -8.0));
    REQUIRE(UseAt(Session, Find("OfficeDrawer"), -13.25, 0.64, -8.0));
    world::EntityId AccessCard{};
    World.Each<games::horror_sample::KeyPickupComponent>([&](world::EntityId Entity,
                                                             const games::horror_sample::KeyPickupComponent& Pickup) {
        if (Pickup.Key == "access_card"_id) {
            AccessCard = Entity;
        }
    });
    REQUIRE(AccessCard.IsValid());
    REQUIRE(UseAt(Session, AccessCard, -13.15, 0.75, -8.0));
    // The kitchen, and out through its back door.
    REQUIRE(RunTo(Session, -9.0, -7.6));
    REQUIRE(RunTo(Session, -9.0, -5.0));
    REQUIRE(RunTo(Session, -13.0, -5.0));
    REQUIRE(RunTo(Session, -12.9, 0.0));
    REQUIRE(UseAt(Session, Find("KitchenDoor"), -14.0, 1.2, 0.0));
    REQUIRE(RunTo(Session, -16.0, 0.0));
    REQUIRE(RunTo(Session, -16.0, 3.0));
    REQUIRE(UseAt(Session, Find("LoadingDockDoor"), -18.0, 1.2, 3.0));
    // The round ends at the edge of the yard's exit zone, so this run stops there.
    (void)RunTo(Session, -20.0, 3.0);

    const core::Json End = Session.GameState();
    INFO("game state: " << core::ToCompactJsonText(End));
    CHECK(End["state"] == "Escaped");
    const auto* Memos = World.TryGet<games::horror_sample::MemoLogComponent>(FindPlayerCharacter(World));
    REQUIRE(Memos != nullptr);
    CHECK(Memos->Read == std::vector<core::StringId>{"night_manager_note"_id});

    // After the escaped pause the scene starts again on the title.
    Session.Step(250);
    CHECK(Session.GameState()["state"] == "Title");
}

TEST_CASE(
    "Horror Sample: the chaser patrols, sees the player, follows them through a door, loses them in a wardrobe, "
    "searches "
    "and patrols again",
    "[horror_sample][game_project][slow]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Chaser = BringChaser(Session);
    // The linen room: its door in the south corridor's wall at x 8, and its wardrobe against its north wall.
    const world::EntityId RoomDoor = World.FindEntityByName("LinenRoomDoor");
    const world::EntityId WardrobeDoor = World.FindEntityByName("WardrobeLinenDoor");
    REQUIRE(RoomDoor.IsValid());
    REQUIRE(WardrobeDoor.IsValid());
    constexpr f64 DoorX = 8.0;
    constexpr f64 InRoomZ = 2.4;
    constexpr f64 CorridorZ = 5.0;
    constexpr f64 LinenWardrobeX = 10.0;
    constexpr f64 LinenWardrobeInsideZ = -3.4;
    constexpr f64 LinenWardrobeFrontZ = -1.8;
    const auto Teleport = [&](f64 X, f64 Z) {
        World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {X, 0.0, Z}});
        Session.Step(2);
    };
    const auto Shut = [&](world::EntityId Door) {
        const core::WorldPosition64 Panel = DoorPanelCenter(World, Door);
        const core::WorldPosition64 Eye = CameraView(World).Position;
        Session.Step(
            1,
            LookToward(
                World,
                core::Vec3{
                    static_cast<f32>(Panel.X - Eye.X),
                    static_cast<f32>(Panel.Y - Eye.Y),
                    static_cast<f32>(Panel.Z - Eye.Z)
                }
            )
        );
        Session.Step(1, {{"actions", {"interact"}}});
        return !IsDoorOpen(World, Door);
    };

    // The player readies a way out of sight in the linen room: its wardrobe and its door stand open.
    Teleport(LinenWardrobeX, LinenWardrobeFrontZ);
    REQUIRE(UseDoor(Session, WardrobeDoor));
    Teleport(DoorX, InRoomZ);
    REQUIRE(UseDoor(Session, RoomDoor));
    REQUIRE(IsDoorOpen(World, WardrobeDoor));
    REQUIRE(IsDoorOpen(World, RoomDoor));
    // And waits in the room, out of the corridor's sight, while the chaser patrols the ring corridor round to the south
    // corridor, walking east toward the room.
    Teleport(5.0, 0.0);
    bool Approaching = false;
    for (i32 Frame = 0; Frame < 120 * 60 && !Approaching; Frame += 10) {
        Session.Step(10);
        REQUIRE(ChaserStateName(World, Chaser) == "patrol"_id);
        const core::WorldPosition64 At = PositionOf(World, Chaser);
        Approaching = At.Z > 3.0 && At.X > -3.0 && At.X < -1.0;
    }
    INFO("chaser at " << PositionOf(World, Chaser).X << ", " << PositionOf(World, Chaser).Z);
    REQUIRE(Approaching);

    // The player steps out through the doorway into the corridor in front of it: it sees them and chases.
    REQUIRE(RunTo(Session, DoorX, InRoomZ));
    REQUIRE(RunTo(Session, DoorX, CorridorZ));
    REQUIRE(StepUntilState(Session, Chaser, "chase"_id, 30));
    // Back into the room, shutting its door behind them, and into the wardrobe, shutting that too.
    REQUIRE(RunTo(Session, DoorX, InRoomZ));
    REQUIRE(Shut(RoomDoor));
    REQUIRE(RunTo(Session, LinenWardrobeX, LinenWardrobeFrontZ));
    REQUIRE(RunTo(Session, LinenWardrobeX, LinenWardrobeInsideZ));
    REQUIRE(Shut(WardrobeDoor));
    REQUIRE(Session.GameState()["state"] == "Playing");

    // The chaser follows where it last saw or heard them: it opens the room's door and walks in. It never sees the
    // player in the shut wardrobe, so it searches, then patrols again; it never opens the wardrobe.
    bool CameIn = false;
    bool Searched = false;
    bool Patrolling = false;
    for (i32 Frame = 0; Frame < 40 * 60 && !Patrolling; ++Frame) {
        Session.Step(1);
        REQUIRE(Session.GameState()["state"] == "Playing");
        REQUIRE_FALSE(IsDoorOpen(World, WardrobeDoor));
        CameIn = CameIn || PositionOf(World, Chaser).Z < InRoomZ;
        const core::StringId State = ChaserStateName(World, Chaser);
        Searched = Searched || State == "search"_id;
        Patrolling = Searched && State == "patrol"_id;
    }
    INFO("chaser at " << PositionOf(World, Chaser).X << ", " << PositionOf(World, Chaser).Z);
    CHECK(IsDoorOpen(World, RoomDoor));
    CHECK(CameIn);
    CHECK(Searched);
    REQUIRE(Patrolling);
    // Back on its round: it walks out of the room into the corridor.
    bool LeftRoom = false;
    for (i32 Frame = 0; Frame < 20 * 60 && !LeftRoom; Frame += 10) {
        Session.Step(10);
        LeftRoom = PositionOf(World, Chaser).Z > CorridorZ - 0.5;
    }
    CHECK(LeftRoom);
    CHECK(Session.GameState()["state"] == "Playing");
}

namespace {

// Where the chaser stands and what it thinks after one frame, compared bit for bit between runs.
struct ChaserFrame {
    plana::core::WorldPosition64 Position{};
    plana::core::Quat Rotation{};
    plana::core::StringId State;
    plana::u32 StateTicks = 0;
    plana::u32 SinceSeenTicks = 0;
    plana::core::WorldPosition64 LastKnownPosition{};

    bool operator==(const ChaserFrame&) const = default;
};

// 1,000 frames after the chaser comes, with the same input every run: it patrols, sees the player stepping into the
// north corridor ahead of it, chases where they vanished and then searches there.
[[nodiscard]] std::vector<ChaserFrame> RecordChaser(plana::u32 WorkerThreads) {
    using namespace plana;
    SampleSession Session{WorkerThreads};
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Chaser = BringChaser(Session);
    const world::EntityId Controller = ChaserControllerOf(World, Chaser);
    std::vector<ChaserFrame> Frames;
    Frames.reserve(1000);
    for (i32 Frame = 0; Frame < 1000; ++Frame) {
        // The player waits in the lobby, stands 0.5 s in the north corridor ahead of the chaser, and is gone again.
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
            .StateTicks = Behavior.StateTicks,
            .SinceSeenTicks = Behavior.SinceSeenTicks,
            .LastKnownPosition = World.Get<games::horror_sample::ChaserComponent>(Controller).LastKnownPosition,
        });
    }
    return Frames;
}

// The first frame where B differs from A; -1 when none does.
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
    "Horror Sample: the chaser repeats 1,000 frames exactly with the same input, on one worker thread or four",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    const std::vector<ChaserFrame> First = RecordChaser(4);
    // The run saw the chaser patrol, chase and search.
    const auto Visited = [&](core::StringId State) {
        return std::ranges::any_of(First, [&](const ChaserFrame& Frame) {
            return Frame.State == State;
        });
    };
    CHECK(Visited("patrol"_id));
    CHECK(Visited("chase"_id));
    CHECK(Visited("search"_id));

    CHECK(FirstDifference(First, RecordChaser(4)) == -1);
    CHECK(FirstDifference(First, RecordChaser(1)) == -1);
}
