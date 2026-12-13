#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>

#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameInspect.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using plana::games::horror_sample::DoorComponent;
using plana::games::horror_sample::KeyRingComponent;

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(plana::gameplay::IGameModule& Module) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-horror-sample";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/horror_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    return Config;
}

class SampleSession {
public:
    SampleSession() {
        PreviousConsole = plana::core::Logger::IsConsoleEnabled();
        plana::core::Logger::SetConsoleEnabled(false);
        Initialized = Engine.Initialize(MakeSampleConfig(Module)).has_value();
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

    [[nodiscard]] plana::core::Json GameState() {
        return Call("subsystem_inspect", {{"subsystem", "game"}})["state"];
    }

    plana::games::horror_sample::HorrorSampleModule Module;
    plana::runtime::Runtime Engine;
    bool Initialized = false;

private:
    bool PreviousConsole = false;
    std::optional<plana::agent::AgentDispatcher> Dispatcher;
};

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

}  // namespace

TEST_CASE("Horror Sample: a key goes on the ring once and opens only its own locked door", "[horror_sample]") {
    using namespace plana;
    using namespace plana::games::horror_sample;

    KeyRingComponent Ring{};
    CHECK(AddKey(Ring, "office_key"_id));
    CHECK_FALSE(AddKey(Ring, "office_key"_id));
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
    // One door per room (11) and the loading dock's.
    CHECK(State["doors"].Size() == 12u);
    const core::Json* Office = FindByName(State["doors"], "OfficeDoor");
    const core::Json* Kitchen = FindByName(State["doors"], "KitchenDoor");
    REQUIRE(Office != nullptr);
    REQUIRE(Kitchen != nullptr);
    CHECK((*Office)["required_key"] == "office_key");
    CHECK((*Kitchen)["required_key"] == "access_card");
    CHECK((*Office)["open"] == false);
    REQUIRE(State["key_pickups"].Size() == 2u);
    REQUIRE(State["key_rings"].Size() == 1u);
    CHECK(State["key_rings"][0]["keys"].IsEmpty());

    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    REQUIRE(Character.IsValid());
    CHECK(World.TryGet<gameplay::InteractorComponent>(Character) != nullptr);
}

TEST_CASE(
    "Horror Sample: an agent walks to the lobby door and opens it with the interact action alone",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Door = World.FindEntityByName("LobbyDoor");
    REQUIRE(Door.IsValid());
    const core::Quat ClosedRotation = World.TryGet<world::TransformComponent>(Door)->Rotation;

    // The player starts in the lobby facing the door 3 m ahead: walk up to it, then use it.
    Session.Step(40, {{"keys", {"KeyW"}}});
    Session.Step(20);
    const world::EntityId Character = FindPlayerCharacter(World);
    const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(Character);
    REQUIRE(Focus != nullptr);
    const core::WorldPosition64 Standing = World.TryGet<world::TransformComponent>(Character)->Position;
    INFO(
        "character at x " << Standing.X << ", z " << Standing.Z << ", focusing '"
                          << gameplay::EntityNameOrEmpty(World, World.Resolve(Focus->Focused)) << "'"
    );
    REQUIRE(World.Resolve(Focus->Focused) == Door);
    CHECK(Focus->Prompt == "prompt.door");
    PressInteract(Session);

    const core::Json After = Session.GameState();
    const core::Json* Opened = FindByName(After["doors"], "LobbyDoor");
    REQUIRE(Opened != nullptr);
    CHECK((*Opened)["open"] == true);
    const core::Quat OpenRotation = World.TryGet<world::TransformComponent>(Door)->Rotation;
    CHECK(std::abs(glm::dot(OpenRotation, ClosedRotation)) < 0.9f);
}

TEST_CASE(
    "Horror Sample: the office stays locked until the agent brings the office key from the bar",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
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
    CHECK_FALSE(World.TryGet<DoorComponent>(OfficeDoor)->Open);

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
