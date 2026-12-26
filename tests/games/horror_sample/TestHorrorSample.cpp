#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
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
#include "plana/render/ShaderInterop.h"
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

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(
    plana::u32 WorkerThreads,
    const std::filesystem::path& SaveDirectory
) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-horror-sample";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/horror_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = WorkerThreads;
    Config.SaveDirectory = SaveDirectory.string();
    return Config;
}

class SampleSession {
public:
    explicit SampleSession(
        plana::u32 WorkerThreads = 2,
        const std::optional<std::filesystem::path>& SaveDirectory = {}
    ) {
        PreviousConsole = plana::core::Logger::IsConsoleEnabled();
        plana::core::Logger::SetConsoleEnabled(false);
        Initialized =
            Engine.Initialize(MakeSampleConfig(WorkerThreads, SaveDirectory.value_or(Saves.Path)), &Module).has_value();
        if (Initialized) {
            plana::test::StepJoinTick(Engine);
            Dispatcher.emplace(Commands, "test");
        }
    }
    ~SampleSession() {
        Dispatcher.reset();
        Engine.Shutdown();
        plana::core::Logger::SetConsoleEnabled(PreviousConsole);
    }
    SampleSession(const SampleSession&) = delete;
    SampleSession& operator=(const SampleSession&) = delete;

    plana::core::Json Call(const char* Method, const plana::core::Json& Params) {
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

    void Step(plana::i32 Frames, const plana::core::Json& Input = plana::core::Json::MakeObject()) {
        plana::core::Json Repeated = Input;
        Repeated["repeat"] = Frames;
        Call("sim_step", {{"frames", Frames}, {"inputs", plana::core::Json::MakeArray({Repeated})}});
    }

    void StartRound() {
        Step(1, {{"actions", {"interact"}}});
        Step(1);
    }

    [[nodiscard]] plana::core::Json GameStateName() {
        return Call("engine_state", {{"subsystem", "game"}})["game_state"];
    }

    // Everything the tests compare about a round. Too slow for every frame.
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
            {"state", GameStateName()},
            {"chasers", std::move(Chasers)},
            {"key_rings", std::move(Rings)},
            {"doors", std::move(Doors)},
            {"key_pickups", std::move(Pickups)},
        };
    }

    plana::test::ScopedTemporaryDirectory Saves{"plana_horror_saves"};
    plana::games::horror_sample::HorrorSampleModule Module;
    plana::runtime::Runtime Engine;
    bool Initialized = false;

private:
    bool PreviousConsole = false;
    plana::agent::EditorCommandRegistry Commands{Engine};
    std::optional<plana::agent::AgentDispatcher> Dispatcher;
};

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
    Session.Step(1, {{"actions", {"interact"}}});
    Session.Step(60);
    for (plana::i32 Second = 0; Second < 10 && CutsceneRunning(Session.Engine.GetWorld()); ++Second) {
        Session.Step(60);
    }
}

[[nodiscard]] std::vector<std::string> SoundsPlaying(SampleSession& Session) {
    std::vector<std::string> Names;
    const plana::core::Json Inspected = Session.Engine.GetAudioEngine().Inspect();
    for (const plana::core::Json& Stream : Inspected["streams"].Elements()) {
        if (Stream["playing"] != true) {
            continue;  // Opened ahead and paused, such as a cutscene's sound before the cutscene plays.
        }
        const std::string* Name = Stream["name"].AsString();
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
        core::ToDegrees(core::WrapSigned(core::Radians{core::YawOf(Wanted) - core::YawOf(Forward)})).Value;
    const f32 DownDeg = core::ToDegrees(core::Radians{std::asin(-Wanted.y) - std::asin(-Forward.y)}).Value;
    const f32 Units = LookUnitsPerDeg(World);
    return core::Json{{"look_delta", {-TurnDeg * Units, DownDeg * Units}}};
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
        Session.Step(Frames, {{"keys", {"KeyW", "LeftShift"}}});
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

TEST_CASE("Horror Sample: a key goes on the ring once and opens only its own locked door", "[horror_sample]") {
    using namespace plana;
    using namespace plana::games::horror_sample;

    KeyRingComponent Ring{};
    AddKey(Ring, "office_key"_id);
    AddKey(Ring, "office_key"_id);
    CHECK(Ring.Keys.size() == 1u);
    CHECK(HasKey(Ring, "office_key"_id));
    CHECK_FALSE(HasKey(Ring, "access_card"_id));

    DoorComponent Plain{};
    const KeyRingComponent NoKeys{};
    CHECK(ApplyDoorAction(Plain, OpenDoorAction, NoKeys) == DoorActionResult::Opened);
    CHECK(Plain.Open);
    // A second open intent on an already-open door is ignored and never closes it.
    CHECK(ApplyDoorAction(Plain, OpenDoorAction, NoKeys) == DoorActionResult::Ignored);
    CHECK(Plain.Open);
    CHECK(ApplyDoorAction(Plain, CloseDoorAction, NoKeys) == DoorActionResult::Closed);
    CHECK_FALSE(Plain.Open);
    CHECK_FALSE(Plain.Unlocked);
    CHECK(ApplyDoorAction(Plain, CloseDoorAction, NoKeys) == DoorActionResult::Ignored);

    DoorComponent Kitchen{.RequiredKey = "access_card"_id};
    CHECK_FALSE(CanOperateDoor(Kitchen, NoKeys));
    CHECK(ApplyDoorAction(Kitchen, OpenDoorAction, Ring) == DoorActionResult::Locked);
    CHECK_FALSE(Kitchen.Open);
    CHECK_FALSE(Kitchen.Unlocked);

    DoorComponent Office{.RequiredKey = "office_key"_id};
    CHECK(ApplyDoorAction(Office, OpenDoorAction, Ring) == DoorActionResult::Opened);
    CHECK(Office.Open);
    CHECK(Office.Unlocked);
    CHECK(ApplyDoorAction(Office, CloseDoorAction, NoKeys) == DoorActionResult::Closed);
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
    CHECK(State["doors"].Size() == 16u);
    const core::Json* Office = FindByName(State["doors"], "OfficeDoor");
    const core::Json* Kitchen = FindByName(State["doors"], "KitchenDoor");
    REQUIRE(Office != nullptr);
    REQUIRE(Kitchen != nullptr);
    CHECK((*Office)["required_key"] == "office_key");
    CHECK((*Kitchen)["required_key"] == "access_card");
    CHECK((*Office)["open"] == false);
    REQUIRE(State["key_pickups"].Size() == 1u);
    REQUIRE(State["key_rings"].Size() == 1u);
    CHECK(State["key_rings"][0]["keys"].IsEmpty());
    CHECK(Session.Call("world_query", {{"with_components", {"Memo"}}})["entities"].Size() == 3u);
    CHECK(Session.Call("world_query", {{"with_components", {"Drawer"}}})["entities"].Size() == 1u);
    CHECK(Session.Call("world_query", {{"with_components", {"ReverbZone"}}})["entities"].Size() == 12u);
    CHECK(Session.Call("world_query", {{"with_components", {"AmbientSound"}}})["entities"].Size() == 2u);
    Session.Step(30);
    const core::Json Reverb = Session.Engine.GetAudioEngine().Inspect()["effects_reverb"];
    CHECK(Reverb["decay_sec"].AsF32() == 0.6f);
    CHECK(test::ValueOf(Reverb["wet_gain"].AsF32()) == Catch::Approx(0.158489f));
    CHECK(State["state"] == "Title");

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
    CHECK(Focus->SelectedAction == "open"_id);
    CHECK(Focus->Prompt == "prompt.open_door");
    Session.Step(1, {{"actions", {"interact"}}});
    CHECK(SoundsPlaying(Session) == std::vector<std::string>{"game://audio/door_open.wav"});
    Session.Step(60);

    const core::Json After = Session.GameState();
    const core::Json* Opened = FindByName(After["doors"], "LobbyDoor");
    REQUIRE(Opened != nullptr);
    CHECK((*Opened)["open"] == true);
    const core::Quat OpenRotation = World.Get<world::TransformComponent>(Door).Rotation;
    CHECK(std::abs(glm::dot(OpenRotation, ClosedRotation)) < 0.9f);
    if (World.Resolve(Focus->Focused) == Door) {
        CHECK(Focus->SelectedAction == "close"_id);
        CHECK(Focus->Prompt == "prompt.close_door");
    }
}

TEST_CASE(
    "Horror Sample: a world rebuilt in place keeps the opened door, the game state and the tick",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    Session.StartRound();
    world::World& World = Session.Engine.GetWorld();
    Session.Step(40, {{"keys", {"KeyW"}}});
    Session.Step(20);
    Session.Step(1, {{"actions", {"interact"}}});
    Session.Step(60);
    const core::Json Before = Session.GameState();
    const core::Json* OpenedBefore = FindByName(Before["doors"], "LobbyDoor");
    REQUIRE(OpenedBefore != nullptr);
    REQUIRE((*OpenedBefore)["open"] == true);
    const u64 TickBefore = Session.Engine.GetStats().SimTicksExecuted;
    const u64 GenerationBefore = Session.Engine.GetSceneGeneration();

    const gameplay::IGameModule* const Module = Session.Engine.TryGetGameModule();
    CHECK(test::FailureMessage(Session.Engine.SwapGameModule(nullptr)).contains("rebuild world"));
    CHECK(Session.Engine.TryGetGameModule() == Module);
    CHECK(Session.Engine.GetSceneGeneration() == GenerationBefore);
    CHECK(Session.GameState() == Before);

    const core::Result<std::vector<std::string>> Dropped = Session.Engine.RebuildWorld();
    REQUIRE(Dropped);
    CHECK(Dropped->empty());
    CHECK(&Session.Engine.GetWorld() == &World);
    CHECK(Session.Engine.GetSceneGeneration() > GenerationBefore);
    CHECK(Session.Engine.GetStats().SimTicksExecuted == TickBefore);
    CHECK(Session.GameState() == Before);

    Session.Step(30);
    const core::Json After = Session.GameState();
    const core::Json* OpenedAfter = FindByName(After["doors"], "LobbyDoor");
    REQUIRE(OpenedAfter != nullptr);
    CHECK((*OpenedAfter)["open"] == true);
    CHECK(Session.Engine.GetStats().SimTicksExecuted == TickBefore + 30u);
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

    REQUIRE(StandAndAimAt(Session, Character, -9.0, -4.9, OfficeDoor));
    CHECK(World.Get<gameplay::InteractorRuntimeComponent>(Character).Prompt == "prompt.open_door");
    Session.Step(1, {{"actions", {"interact"}}});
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
    "Horror Sample: a drawer shows its contents on its first opening only; a memo is logged once",
    "[horror_sample]"
) {
    using namespace plana;
    using namespace plana::games::horror_sample;

    DrawerComponent Drawer{};
    CHECK(ApplyDrawerAction(Drawer, OpenDrawerAction) == DrawerActionResult::OpenedFirstTime);
    CHECK(Drawer.Open);
    CHECK(Drawer.OpenedBefore);
    CHECK(ApplyDrawerAction(Drawer, OpenDrawerAction) == DrawerActionResult::Ignored);
    CHECK(ApplyDrawerAction(Drawer, CloseDrawerAction) == DrawerActionResult::Closed);
    CHECK_FALSE(Drawer.Open);
    CHECK(ApplyDrawerAction(Drawer, OpenDrawerAction) == DrawerActionResult::Opened);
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
    CHECK(ChaserStateOf(core::StringId{}) == ChaserState::Patrol);

    const ChaserComponent Chaser{};
    CHECK(ChaserSpeedMps(Chaser, ChaserState::Chase) == 1.9f);
    CHECK(ChaserSpeedMps(Chaser, ChaserState::Patrol) == 1.2f);
    CHECK(ChaserSpeedMps(Chaser, ChaserState::Search) == 1.2f);

    const RunningNoiseComponent Running{};
    CHECK_FALSE(IsHeardRunning(Running, 2.0f));
    CHECK(IsHeardRunning(Running, 3.0f));
    CHECK(IsHeardRunning(Running, 4.5f));

    CHECK(IsCatching(Chaser, {0.0, 0.0, 0.0}, {1.1, 0.0, 0.0}, true));
    CHECK(IsCatching(Chaser, {0.0, 0.0, 0.0}, {0.0, 1.7, 1.2}, true));  // Height does not count.
    CHECK_FALSE(IsCatching(Chaser, {0.0, 0.0, 0.0}, {1.0, 0.0, 0.7}, true));
    CHECK_FALSE(IsCatching(Chaser, {0.0, 0.0, 0.0}, {0.5, 0.0, 0.0}, false));

    const HidingSpotComponent Spot{};
    CHECK(OpensHidingSpot(Spot, ChaserState::Chase, 2.2));
    CHECK(OpensHidingSpot(Spot, ChaserState::Search, 0.4));
    CHECK_FALSE(OpensHidingSpot(Spot, ChaserState::Chase, 2.3));
    CHECK_FALSE(OpensHidingSpot(Spot, ChaserState::Patrol, 0.4));
}

TEST_CASE("Horror Sample: reach holds at its edge and away from the origin", "[horror_sample]") {
    using namespace plana;
    using namespace plana::games::horror_sample;

    const ChaserComponent Chaser{.CatchDistanceM = 5.0f};
    CHECK(IsCatching(Chaser, {1.0, 0.0, 1.0}, {4.0, 0.0, 5.0}, true));
    CHECK_FALSE(IsCatching(Chaser, {1.0, 0.0, 1.0}, {4.0, 0.0, 5.5}, true));
}

TEST_CASE("Horror Sample: a search walks to where the chaser lost the player, then around it", "[horror_sample]") {
    using namespace plana;
    using namespace plana::games::horror_sample;

    ChaserComponent Chaser{.SearchSpotDistanceM = 2.0f};
    Chaser.LastKnownPosition = {8.0, 0.0, 4.0};
    const auto At = [&](u32 Spot) {
        const core::WorldPosition64 Position = SearchSpotPosition(Chaser, Spot);
        return std::vector<f64>{Position.X, Position.Y, Position.Z};
    };
    CHECK(At(0) == std::vector<f64>{8.0, 0.0, 4.0});
    CHECK(At(1) == std::vector<f64>{8.0, 0.0, 2.0});  // Forward (-Z).
    CHECK(At(2) == std::vector<f64>{10.0, 0.0, 4.0});  // Right (+X).
    CHECK(At(3) == std::vector<f64>{8.0, 0.0, 6.0});
    CHECK(At(4) == std::vector<f64>{6.0, 0.0, 4.0});
    CHECK(At(5) == At(1));
}

TEST_CASE("Horror Sample: the chaser patrols to where the points of a moved group stand", "[horror_sample]") {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    Session.StartRound();
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    std::vector<world::EntityId> Points;
    World.Each<games::horror_sample::ChaserPatrolPointComponent>(
        [&](world::EntityId Entity, const games::horror_sample::ChaserPatrolPointComponent&) {
            Points.push_back(Entity);
        }
    );
    REQUIRE_FALSE(Points.empty());
    const world::EntityId Group = World.Spawn("PatrolGroup");
    World.AddOrReplace<world::TransformComponent>(Group, world::TransformComponent{.Position = {100.0, 0.0, 0.0}});
    std::vector<core::WorldPosition64> Places;
    Places.reserve(Points.size());
    for (const world::EntityId Point : Points) {
        world::TransformComponent Local = World.Get<world::TransformComponent>(Point);
        Places.push_back(Local.Position);
        Local.Position = Local.Position.Translated(core::Vec3{-100.0f, 0.0f, 0.0f});
        World.Set(Point, Local);
        World.AddOrReplace<world::ChildOfComponent>(Point, world::ChildOfComponent{.Parent = World.MakeRef(Group)});
    }
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, World.FindEntityByName("OfficeKeyItem")));
    PressInteract(Session);
    const auto* Walk = World.TryGet<navigation::NavigationAgentRuntimeComponent>(World.FindEntityByName("Chaser"));
    REQUIRE(Walk != nullptr);
    INFO("walks to " << Walk->Destination.X << ", " << Walk->Destination.Z);
    CHECK(std::ranges::any_of(Places, [&](const core::WorldPosition64& Place) {
        return Place.DistanceTo(Walk->Destination) < 0.5;
    }));
}

TEST_CASE("Horror Sample: a search goes on to the next spot only once the walk there has stopped", "[horror_sample]") {
    using namespace plana;
    using namespace plana::games::horror_sample;

    CHECK(NextSearchSpot(ChaserState::Search, 0u, false) == 0u);
    CHECK(NextSearchSpot(ChaserState::Search, 0u, true) == 1u);
    CHECK(NextSearchSpot(ChaserState::Search, 2u, true) == 3u);
    CHECK(NextSearchSpot(ChaserState::Search, 4u, true) == 1u);
    CHECK(NextSearchSpot(ChaserState::Search, 3u, false) == 3u);
    CHECK(NextSearchSpot(ChaserState::Chase, 3u, true) == 0u);
    CHECK(NextSearchSpot(ChaserState::Patrol, 2u, false) == 0u);

    const core::WorldPosition64 Spot{8.0, 0.0, 4.0};
    navigation::NavigationAgentRuntimeComponent Walk{
        .Status = navigation::NavigationAgentStatus::Arrived,
        .Destination = Spot
    };
    const ChaserComponent Chaser{};
    CHECK(HasWalkEndedAt(Chaser, &Walk, Spot));
    CHECK_FALSE(HasWalkEndedAt(Chaser, &Walk, {8.0, 0.0, 5.0}));
    CHECK(HasWalkEndedAt(ChaserComponent{.RetargetM = 1.5}, &Walk, {8.0, 0.0, 5.0}));
    Walk.Status = navigation::NavigationAgentStatus::Unreachable;
    CHECK(HasWalkEndedAt(Chaser, &Walk, Spot));
    Walk.Status = navigation::NavigationAgentStatus::Moving;
    CHECK_FALSE(HasWalkEndedAt(Chaser, &Walk, Spot));
    Walk.Status = navigation::NavigationAgentStatus::Idle;
    CHECK_FALSE(HasWalkEndedAt(Chaser, &Walk, Spot));
    CHECK_FALSE(HasWalkEndedAt(Chaser, nullptr, Spot));
}

TEST_CASE(
    "Horror Sample: the first key brings the chaser and saves a checkpoint; a catch ends the round and loads it",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId KeyItem = World.FindEntityByName("OfficeKeyItem");
    CHECK(Session.GameStateName() == "Title");
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    Session.StartRound();
    CHECK(Session.GameStateName() == "Playing");
    CHECK(World.IsAlive(KeyItem));
    CHECK(Session.GameState()["chasers"].IsEmpty());

    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, KeyItem));
    PressInteract(Session);
    const core::Json WithKey = Session.GameState();
    INFO("game state: " << core::ToCompactJsonText(WithKey));
    REQUIRE(WithKey["chasers"].Size() == 1u);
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
    CHECK(Session.GameStateName() == "Caught");
    CHECK(
        World.Get<navigation::NavigationAgentRuntimeComponent>(Chaser).Status == navigation::NavigationAgentStatus::Idle
    );
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Chaser).MoveInput == core::Vec2{0.0f, 0.0f});
    Session.Step(150);
    const core::Json Restarted = Session.GameState();
    INFO("game state after the restart: " << core::ToCompactJsonText(Restarted));
    CHECK(Restarted["state"] == "Playing");
    CHECK(Restarted["chasers"].Size() == 1u);
    CHECK(Restarted["key_pickups"].IsEmpty());
    REQUIRE(Restarted["key_rings"].Size() == 1u);
    CHECK(Restarted["key_rings"][0]["keys"] == core::Json::MakeArray({"office_key"}));
    const core::WorldPosition64 Back = World.Get<world::TransformComponent>(FindPlayerCharacter(World)).Position;
    CHECK(Back.DistanceTo(core::WorldPosition64{0.0, Back.Y, 0.4}) < 0.5);
}

namespace {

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
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {0.0, 0.0, 8.5}});

    Session.Step(60);
    CHECK(ChaserStateName(World, Chaser) == "patrol"_id);
    const core::WorldPosition64 Start = PositionOf(World, Chaser);
    Session.Step(180);
    CHECK(ChaserStateName(World, Chaser) == "patrol"_id);
    const core::WorldPosition64 Patrolling = PositionOf(World, Chaser);
    INFO("from " << Start.X << ", " << Start.Z << " to " << Patrolling.X << ", " << Patrolling.Z);
    CHECK(Patrolling.Z < -4.0);
    CHECK(Patrolling.X < Start.X);

    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {Patrolling.X - 5.0, 0.0, -5.0}}
    );
    REQUIRE(StepUntilState(Session, Chaser, "chase"_id, 5));
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {0.0, 0.0, 8.5}});
    Session.Step(2);
    REQUIRE(ChaserStateName(World, Chaser) == "chase"_id);
    Session.Step(7 * 60);
    CHECK(ChaserStateName(World, Chaser) == "chase"_id);
    REQUIRE(StepUntilState(Session, Chaser, "search"_id, 90));
    Session.Step(14 * 60);
    CHECK(ChaserStateName(World, Chaser) == "search"_id);
    REQUIRE(StepUntilState(Session, Chaser, "patrol"_id, 90));
    CHECK(Session.GameStateName() == "Playing");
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

    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {15.5, 0.0, -4.0}});
    Session.Step(2);
    REQUIRE(RunTo(Session, 15.5, -2.0));
    INFO("chaser at " << PositionOf(World, Chaser).X << ", " << PositionOf(World, Chaser).Z);
    CHECK(ChaserStateName(World, Chaser) == "search"_id);

    bool DoorOpened = false;
    bool Chased = false;
    for (i32 Frame = 0; Frame < 20 * 60 && !Chased; ++Frame) {
        Session.Step(1);
        const auto* Door = World.TryGet<games::horror_sample::DoorComponent>(LaundryDoor);
        REQUIRE(Door != nullptr);
        DoorOpened = DoorOpened || Door->Open;
        Chased = ChaserStateName(World, Chaser) == "chase"_id || Session.GameStateName() == "Caught";
    }
    CHECK(DoorOpened);
    CHECK(Chased);
}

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

    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {WardrobeX, 0.0, WardrobeFrontZ}}
    );
    Session.Step(2);
    REQUIRE(UseDoor(Session, Door));
    REQUIRE(IsDoorOpen(World, Door));
    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {WardrobeX, 0.0, WardrobeInsideZ}}
    );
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
        Caught = Session.GameStateName() == "Caught";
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

    World.SendRequest(
        physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {WardrobeX, 0.0, WardrobeInsideZ}}
    );
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Chaser), .Position = {WardrobeX, 0.0, 6.6}});
    World.SendRequest(ai::NoiseRequest{.Position = {WardrobeX, 1.0, 8.9}, .RangeM = 6.0f});
    REQUIRE(StepUntilState(Session, Chaser, "search"_id, 5));

    f64 NearestM = 100.0;
    for (i32 Frame = 0; Frame < 16 * 60 && ChaserStateName(World, Chaser) == "search"_id; ++Frame) {
        Session.Step(1);
        const core::WorldPosition64 At = PositionOf(World, Chaser);
        NearestM = std::min(NearestM, std::hypot(At.X - WardrobeX, At.Z - WardrobeInsideZ));
        REQUIRE_FALSE(IsDoorOpen(World, Door));
        REQUIRE(Session.GameStateName() == "Playing");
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

    REQUIRE(RunTo(Session, 0.0, 7.5));
    REQUIRE(UseAt(Session, Find("LobbyDoor"), 0.0, 1.2, 6.0));
    REQUIRE(RunTo(Session, 0.0, 5.0));
    REQUIRE(RunTo(Session, -13.0, 5.0));
    REQUIRE(RunTo(Session, -13.0, -5.0));
    REQUIRE(RunTo(Session, 0.0, -5.2));
    REQUIRE(UseAt(Session, Find("BarDoor"), 0.0, 1.2, -4.0));
    REQUIRE(RunTo(Session, 0.0, -2.0));
    REQUIRE(UseAt(Session, Find("OfficeKeyItem"), 0.0, 0.85, -1.0));
    CHECK(Session.GameState()["chasers"].Size() == 1u);
    REQUIRE(RunTo(Session, 0.0, -5.0));
    REQUIRE(RunTo(Session, -9.0, -5.0));
    REQUIRE(UseAt(Session, Find("OfficeDoor"), -9.0, 1.2, -6.0));
    REQUIRE(RunTo(Session, -9.0, -7.6));
    REQUIRE(RunTo(Session, -12.5, -8.0));
    REQUIRE(UseAt(Session, Find("ManagerMemoItem"), -13.8, 0.83, -8.0));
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
    REQUIRE(RunTo(Session, -9.0, -7.6));
    REQUIRE(RunTo(Session, -9.0, -5.0));
    REQUIRE(RunTo(Session, -13.0, -5.0));
    REQUIRE(RunTo(Session, -12.9, 0.0));
    REQUIRE(UseAt(Session, Find("KitchenDoor"), -14.0, 1.2, 0.0));
    REQUIRE(RunTo(Session, -16.0, 0.0));
    REQUIRE(RunTo(Session, -16.0, 3.0));
    REQUIRE(UseAt(Session, Find("LoadingDockDoor"), -18.0, 1.2, 3.0));
    CHECK_FALSE(RunTo(Session, -20.0, 3.0));  // Escaping ends play on the way.

    const core::Json End = Session.GameState();
    INFO("game state: " << core::ToCompactJsonText(End));
    CHECK(End["state"] == "Escaped");
    const auto* Memos = World.TryGet<games::horror_sample::MemoLogComponent>(FindPlayerCharacter(World));
    REQUIRE(Memos != nullptr);
    CHECK(Memos->Read == std::vector<core::StringId>{"night_manager_note"_id});

    // The ending video's end (or Esc) sends horror.ending_done; a headless run has no screens to send it.
    World.SendRequest(gameplay::UiActionRequest{.Action = "horror.ending_done"_id});
    Session.Step(4);
    CHECK(Session.GameStateName() == "Title");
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

    Teleport(LinenWardrobeX, LinenWardrobeFrontZ);
    REQUIRE(UseDoor(Session, WardrobeDoor));
    Teleport(DoorX, InRoomZ);
    REQUIRE(UseDoor(Session, RoomDoor));
    REQUIRE(IsDoorOpen(World, WardrobeDoor));
    REQUIRE(IsDoorOpen(World, RoomDoor));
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

    REQUIRE(RunTo(Session, DoorX, InRoomZ));
    REQUIRE(RunTo(Session, DoorX, CorridorZ));
    REQUIRE(StepUntilState(Session, Chaser, "chase"_id, 30));
    REQUIRE(RunTo(Session, DoorX, InRoomZ));
    REQUIRE(Shut(RoomDoor));
    REQUIRE(RunTo(Session, LinenWardrobeX, LinenWardrobeFrontZ));
    REQUIRE(RunTo(Session, LinenWardrobeX, LinenWardrobeInsideZ));
    REQUIRE(Shut(WardrobeDoor));
    REQUIRE(Session.GameStateName() == "Playing");

    bool CameIn = false;
    bool Searched = false;
    bool Patrolling = false;
    for (i32 Frame = 0; Frame < 40 * 60 && !Patrolling; ++Frame) {
        Session.Step(1);
        REQUIRE(Session.GameStateName() == "Playing");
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
    bool LeftRoom = false;
    for (i32 Frame = 0; Frame < 20 * 60 && !LeftRoom; Frame += 10) {
        Session.Step(10);
        LeftRoom = PositionOf(World, Chaser).Z > CorridorZ - 0.5;
    }
    CHECK(LeftRoom);
    CHECK(Session.GameStateName() == "Playing");
}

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
    SampleSession Session{WorkerThreads};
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
    "Horror Sample: the chaser repeats 1,000 frames exactly with the same input, on one worker thread or four",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    const std::vector<ChaserFrame> First = RecordChaser(4);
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

TEST_CASE(
    "Horror Sample: each state has its own screen; keys and memos read from the string table",
    "[horror_sample]"
) {
    using namespace plana;
    using namespace plana::games::horror_sample;

    CHECK(ScreenOf(HorrorState::Title) == core::UiScreenPath("game://ui/title.ui.json"));
    CHECK(ScreenOf(HorrorState::Playing) == core::UiScreenPath("game://ui/hud.ui.json"));
    CHECK(ScreenOf(HorrorState::Caught) == core::UiScreenPath("game://ui/caught.ui.json"));
    CHECK(ScreenOf(HorrorState::Escaped) == core::UiScreenPath("game://ui/escaped.ui.json"));
    CHECK(KeyTextKey("office_key"_id) == "item.office_key");
    CHECK(MemoTextKey("kitchen_note"_id) == "memo.kitchen_note");
}

TEST_CASE(
    "Horror Sample: the HUD shows the focused prompt over its object, a read memo while it is looked at, and the keys "
    "carried",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    using games::horror_sample::HorrorHudResource;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const auto Hud = [&]() -> const HorrorHudResource& {
        const auto* Found = World.TryGetResource<HorrorHudResource>();
        REQUIRE(Found != nullptr);
        return *Found;
    };
    const world::EntityId Memo = World.FindEntityByName("FrontDeskMemoItem");
    REQUIRE(Memo.IsValid());
    Session.StartRound();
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
    "Horror Sample: a checkpoint saved at the second key loads in a new run with its keys, doors and drawer",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    using games::horror_sample::DrawerComponent;
    const test::ScopedTemporaryDirectory Saves("plana_horror_checkpoint");
    const auto DoorOf = [](world::World& World, const char* Name) {
        const auto* Door = World.TryGet<DoorComponent>(World.FindEntityByName(Name));
        REQUIRE(Door != nullptr);
        return *Door;
    };
    {
        SampleSession Session(2, Saves.Path);
        REQUIRE(Session.Initialized);
        world::World& World = Session.Engine.GetWorld();
        const world::EntityId Character = FindPlayerCharacter(World);
        const auto Find = [&](const char* Name) {
            const world::EntityId Entity = World.FindEntityByName(Name);
            REQUIRE(Entity.IsValid());
            return Entity;
        };
        Session.StartRound();
        REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, Find("OfficeKeyItem")));
        PressInteract(Session);
        REQUIRE(std::filesystem::exists(Saves.Path / "checkpoint.save.json"));
        World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Character), .Position = {-9.0, 0.0, -5.0}});
        Session.Step(2);
        REQUIRE(UseAt(Session, Find("OfficeDoor"), -9.0, 1.2, -6.0));
        REQUIRE(RunTo(Session, -9.0, -7.6));
        REQUIRE(RunTo(Session, -12.0, -8.0));
        REQUIRE(UseAt(Session, Find("OfficeDrawer"), -13.25, 0.64, -8.0));
        world::EntityId AccessCard{};
        World.Each<games::horror_sample::KeyPickupComponent>(
            [&](world::EntityId Entity, const games::horror_sample::KeyPickupComponent& Pickup) {
                if (Pickup.Key == "access_card"_id) {
                    AccessCard = Entity;
                }
            }
        );
        REQUIRE(AccessCard.IsValid());
        REQUIRE(UseAt(Session, AccessCard, -13.15, 0.75, -8.0));
        CHECK(DoorOf(World, "OfficeDoor").Open);
    }

    SampleSession Session(2, Saves.Path);
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    CHECK(Session.GameStateName() == "Title");
    World.SendRequest(gameplay::LoadGameRequest{.Slot = games::horror_sample::CheckpointSlot});
    Session.Step(60);
    const core::Json Loaded = Session.GameState();
    INFO("game state after loading: " << core::ToCompactJsonText(Loaded));
    CHECK(Loaded["state"] == "Playing");
    CHECK(Loaded["chasers"].Size() == 1u);
    CHECK(Loaded["key_pickups"].IsEmpty());
    REQUIRE(Loaded["key_rings"].Size() == 1u);
    CHECK(Loaded["key_rings"][0]["keys"] == core::Json::MakeArray({"office_key", "access_card"}));
    const DoorComponent Office = DoorOf(World, "OfficeDoor");
    CHECK(Office.Unlocked);
    CHECK(Office.Open);
    CHECK_FALSE(DoorOf(World, "KitchenDoor").Unlocked);
    const auto* Drawer = World.TryGet<DrawerComponent>(World.FindEntityByName("OfficeDrawer"));
    REQUIRE(Drawer != nullptr);
    CHECK(Drawer->Open);
    CHECK(Drawer->OpenedBefore);
    const core::WorldPosition64 At = World.Get<world::TransformComponent>(FindPlayerCharacter(World)).Position;
    CHECK(At.DistanceTo(core::WorldPosition64{-12.0, At.Y, -8.0}) < 1.0);
}

TEST_CASE(
    "Horror Sample: a key taken with the chaser at hand does not load into the same catch again",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    // Within the catch distance the round ends on the tick the key is taken, just outside it soon after.
    for (const f64 ChaserAwayM : {1.1, 1.6}) {
        SampleSession Session;
        REQUIRE(Session.Initialized);
        world::World& World = Session.Engine.GetWorld();
        const world::EntityId Chaser = BringChaser(Session);
        const core::WorldPosition64 ChaserStart = PositionOf(World, World.FindEntityByName("ChaserStart"));
        const world::EntityId Character = FindPlayerCharacter(World);
        const core::WorldPosition64 Player = PositionOf(World, Character);
        const world::EntityId Key = World.Spawn("SecondKey");
        World.AddOrReplace<world::TransformComponent>(
            Key,
            world::TransformComponent{.Position = Player.Translated(core::DVec3{0.0, 1.0, 0.5})}
        );
        World.AddOrReplace<games::horror_sample::KeyPickupComponent>(Key).Key = "second_key"_id;
        World.AddOrReplace<gameplay::InteractableComponent>(Key).Actions = {
            gameplay::InteractionActionItem{.Action = games::horror_sample::TakeKeyAction, .Prompt = "take"},
        };
        Session.Step(1);
        World.SendRequest(
            physics::TeleportRequest{
                .Target = World.MakeRef(Chaser),
                .Position = Player.Translated(core::DVec3{0.0, 0.0, -ChaserAwayM}),
                .Rotation = core::RotationFacing(-core::Axis::Forward),
            }
        );
        World.SendRequest(
            gameplay::InteractRequest{
                .Interactor = World.MakeRef(Character),
                .Target = World.MakeRef(Key),
                .Action = games::horror_sample::TakeKeyAction,
            }
        );
        Session.Step(1);
        INFO("chaser " << ChaserAwayM << " m away");
        REQUIRE_FALSE(World.IsAlive(Key));
        for (i32 Tick = 0; Tick < 240 && Session.GameStateName() != "Caught"; ++Tick) {
            Session.Step(1);
        }
        REQUIRE(Session.GameStateName() == "Caught");

        Session.Step(150);
        CHECK(Session.GameStateName() == "Playing");
        const world::EntityId Again = World.FindEntityByName("Chaser");
        REQUIRE(Again.IsValid());
        CHECK(PositionOf(World, Again).DistanceTo(ChaserStart) < 3.0);
        Session.Step(120);
        CHECK(Session.GameStateName() == "Playing");
    }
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

TEST_CASE(
    "Horror Sample: the first key plays the chaser's reveal once; the player waits and the chaser stands until it ends",
    "[horror_sample][game_project]"
) {
    using namespace plana;
    const test::ScopedTemporaryDirectory Saves("plana_horror_reveal");
    SampleSession Session(2, Saves.Path);
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = FindPlayerCharacter(World);
    const world::EntityId Start = World.FindEntityByName("ChaserStart");
    const world::EntityId RevealCamera = World.FindEntityByName("ChaserRevealCamera");
    const world::EntityId PlayerCamera = World.FindEntityByName("PlayerCamera");
    REQUIRE(Start.IsValid());
    REQUIRE(RevealCamera.IsValid());
    REQUIRE(PlayerCamera.IsValid());
    Session.StartRound();
    REQUIRE(StandAndAimAt(Session, Character, 0.0, 0.4, World.FindEntityByName("OfficeKeyItem")));
    Session.Step(1, {{"actions", {"interact"}}});
    Session.Step(30);

    const auto RevealRunning = [&] {
        return World.Get<world::SequencePlayerRuntimeComponent>(Start).IsRunning();
    };
    REQUIRE(RevealRunning());
    CHECK(World.Get<world::CameraComponent>(RevealCamera).IsActive);
    // The first shot's keys are relative to ChaserStart (13, 0, 0, turned 180 degrees): it looks down the corridor at
    // the marker from 4.8 m to 3.9 m in front of it.
    const world::TransformComponent& Shot = World.Get<world::TransformComponent>(RevealCamera);
    CHECK(Shot.Position.X == Catch::Approx(13.0).margin(1e-4));
    CHECK(Shot.Position.Z > 3.9);
    CHECK(Shot.Position.Z < 4.8);
    CHECK(Shot.GetForward().z < -0.9f);
    const world::EntityId Chaser = World.FindEntityByName("Chaser");
    REQUIRE(Chaser.IsValid());
    CHECK(World.Get<world::SequencePlayerComponent>(Start).Bindings.at("Chaser"_id).Id == World.GetUuid(Chaser));
    const core::WorldPosition64 ChaserBefore = PositionOf(World, Chaser);
    const core::WorldPosition64 PlayerBefore = World.Get<world::TransformComponent>(Character).Position;
    Session.Step(120, {{"keys", {"KeyW", "LeftShift"}}});
    CHECK(RevealRunning());
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Chaser).ExternalDriveApplied);
    CHECK(PositionOf(World, Chaser).DistanceTo(ChaserBefore) < 0.05);
    CHECK(World.Get<world::TransformComponent>(Character).Position.DistanceTo(PlayerBefore) < 0.05);

    // The reveal is 7.4 s long; 2.5 s of it have passed.
    Session.Step(330);
    CHECK_FALSE(RevealRunning());
    CHECK_FALSE(World.Get<anim::AnimatorRuntimeComponent>(Chaser).ExternalDriveApplied);
    CHECK_FALSE(World.Get<world::CameraComponent>(RevealCamera).IsActive);
    CHECK(World.Get<world::CameraComponent>(PlayerCamera).IsActive);
    Session.Step(120);
    CHECK(PositionOf(World, Chaser).DistanceTo(ChaserBefore) > 0.5);
    Session.Step(30, {{"keys", {"KeyW"}}});
    CHECK(World.Get<world::TransformComponent>(Character).Position.DistanceTo(PlayerBefore) > 0.3);

    World.SendRequest(gameplay::LoadGameRequest{.Slot = games::horror_sample::CheckpointSlot});
    Session.Step(30);
    REQUIRE(Session.GameStateName() == "Playing");
    const auto* Loaded = World.TryGet<world::SequencePlayerRuntimeComponent>(World.FindEntityByName("ChaserStart"));
    CHECK((Loaded == nullptr || !Loaded->IsRunning()));
}
