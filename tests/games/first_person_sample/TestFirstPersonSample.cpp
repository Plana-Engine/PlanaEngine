#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestPaths.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(plana::gameplay::IGameModule& Module) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-first-person-sample";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/first_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    return Config;
}

// Presses the fire action on every other frame (a held button is only one press).
[[nodiscard]] nlohmann::json BuildFireInputs(plana::i32 Frames) {
    nlohmann::json Inputs = nlohmann::json::array();
    for (plana::i32 Frame = 0; Frame < Frames; ++Frame) {
        Inputs.push_back(Frame % 2 == 0 ? nlohmann::json{{"actions", {"primary_action"}}} : nlohmann::json::object());
    }
    return Inputs;
}

// Wall block positions by entity, to measure how far the wall was knocked.
[[nodiscard]] std::vector<std::pair<plana::world::EntityId, plana::core::WorldPosition64>> CaptureWallBlocks(
    plana::world::World& World
) {
    std::vector<std::pair<plana::world::EntityId, plana::core::WorldPosition64>> Blocks;
    World.Each<plana::world::NameComponent, plana::world::TransformComponent>(
        [&Blocks](
            plana::world::EntityId Entity,
            const plana::world::NameComponent& Name,
            const plana::world::TransformComponent& Transform
        ) {
            if (Name.Name.starts_with("WallBlock")) {
                Blocks.emplace_back(Entity, Transform.Position);
            }
        }
    );
    return Blocks;
}

class SampleSession {
public:
    SampleSession() {
        PreviousConsole = plana::core::Logger::IsConsoleEnabled();
        plana::core::Logger::SetConsoleEnabled(false);
        Initialized = Engine.Initialize(MakeSampleConfig(Module));
        if (Initialized) {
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

    [[nodiscard]] nlohmann::json Call(const char* Method, nlohmann::json Params) {
        if (!Dispatcher.has_value()) {
            return nlohmann::json::object();
        }
        return Dispatcher->ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", std::move(Params)},
        });
    }

    plana::games::first_person_sample::FirstPersonSampleModule Module;
    plana::runtime::Runtime Engine;
    bool Initialized = false;

private:
    bool PreviousConsole = false;
    std::optional<plana::agent::AgentDispatcher> Dispatcher;
};

}  // namespace

TEST_CASE(
    "First Person Sample: an agent fires a ball that knocks the block wall",
    "[first_person_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const nlohmann::json Start = Session.Call("subsystem_inspect", {{"subsystem", "game"}});
    REQUIRE(Start.contains("result"));
    CHECK(Start["result"]["active"] == "first_person_sample");
    const nlohmann::json& StartState = Start["result"]["state"];
    REQUIRE(StartState["launchers"].size() == 1u);
    CHECK(StartState["launchers"][0]["name"] == "PlayerCamera");
    CHECK(StartState["launchers"][0]["shots_fired"] == 0);
    CHECK(StartState["projectiles"].empty());

    // Let the blocks settle, then remember where the wall stands.
    REQUIRE(Session.Call("sim_step", {{"frames", 60}}).contains("result"));
    const auto WallBefore = CaptureWallBlocks(World);
    REQUIRE(WallBefore.size() == 24u);

    // One shot straight ahead (+Z) at eye height: the wall is 10 m away.
    const nlohmann::json Shot =
        Session.Call("sim_step", {{"frames", 1}, {"inputs", BuildFireInputs(1)}, {"observe", {{"game", true}}}});
    REQUIRE(Shot.contains("result"));
    const nlohmann::json& ShotState = Shot["result"]["observe"]["game"]["state"];
    INFO("game state after the shot: " << ShotState.dump());
    CHECK(ShotState["launchers"][0]["shots_fired"] == 1);
    REQUIRE(ShotState["projectiles"].size() == 1u);
    CHECK(ShotState["projectiles"][0]["launcher"] == "PlayerCamera");
    // The ball is the projectile prefab, spawned with this shot's values and already flying.
    const world::EntityId Ball = World.FindEntityByName("Projectile1");
    REQUIRE(Ball.IsValid());
    const auto* BallPrefab = World.TryGet<world::PrefabComponent>(Ball);
    REQUIRE(BallPrefab != nullptr);
    CHECK(BallPrefab->Path == games::first_person_sample::prefabs::ProjectileBall());
    const auto* BallBody = World.TryGet<physics::RigidBodyComponent>(Ball);
    REQUIRE(BallBody != nullptr);
    CHECK(BallBody->ContinuousCollisionDetection);
    CHECK(BallBody->InitialLinearVelocityMps.z < -1.0f);

    const nlohmann::json Flight = Session.Call("sim_step", {{"frames", 45}, {"observe", {{"game", true}}}});
    REQUIRE(Flight.contains("result"));
    const nlohmann::json& FlightState = Flight["result"]["observe"]["game"]["state"];
    INFO("game state after the flight: " << FlightState.dump());
    REQUIRE(FlightState["projectiles"].size() == 1u);
    CHECK(FlightState["projectiles"][0]["first_hit"].get<std::string>().starts_with("WallBlock"));

    f64 LargestMoveM = 0.0;
    for (const auto& [Entity, Before] : WallBefore) {
        const auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        REQUIRE(Transform != nullptr);
        LargestMoveM = std::max(LargestMoveM, std::sqrt(Transform->Position.DistanceSquaredTo(Before)));
    }
    CHECK(LargestMoveM > 0.1);
}

TEST_CASE("First Person Sample: balls expire and the live count stays capped", "[first_person_sample][game_project]") {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    REQUIRE(Camera.IsValid());
    auto* Launcher = World.TryGet<games::first_person_sample::ProjectileLauncherComponent>(Camera);
    REQUIRE(Launcher != nullptr);
    Launcher->FireIntervalSec = 0.0f;
    Launcher->MaxLiveProjectiles = 2;
    Launcher->ProjectileLifetimeSec = 0.5f;

    // Three presses on frames 0, 2 and 4: the oldest ball makes room for the third.
    const nlohmann::json Burst =
        Session.Call("sim_step", {{"frames", 6}, {"inputs", BuildFireInputs(6)}, {"observe", {{"game", true}}}});
    REQUIRE(Burst.contains("result"));
    const nlohmann::json& BurstState = Burst["result"]["observe"]["game"]["state"];
    INFO("game state after the burst: " << BurstState.dump());
    CHECK(BurstState["launchers"][0]["shots_fired"] == 3);
    CHECK(BurstState["projectiles"].size() == 2u);

    // 0.5 s later every ball is gone.
    const nlohmann::json Later = Session.Call("sim_step", {{"frames", 40}, {"observe", {{"game", true}}}});
    REQUIRE(Later.contains("result"));
    CHECK(Later["result"]["observe"]["game"]["state"]["projectiles"].empty());
    usize LiveBalls = 0;
    World.Each<games::first_person_sample::ProjectileComponent>(
        [&LiveBalls](world::EntityId, const games::first_person_sample::ProjectileComponent&) {
            ++LiveBalls;
        }
    );
    CHECK(LiveBalls == 0u);
}

TEST_CASE(
    "First Person Sample: looking turns the camera and the walking direction",
    "[first_person_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    const world::EntityId Player = World.FindEntityByName("Player");
    REQUIRE(Camera.IsValid());
    REQUIRE(Player.IsValid());

    // Mouse right by 100 units: the profile turns 0.22 degrees per unit, and right is negative yaw.
    REQUIRE(Session
                .Call(
                    "sim_step",
                    {{"frames", 1}, {"inputs", nlohmann::json::array({nlohmann::json{{"look_delta", {100.0f, 0.0f}}}})}}
                )
                .contains("result"));
    const auto* Rig = World.TryGet<gameplay::FirstPersonCameraComponent>(Camera);
    const auto* Look = World.TryGet<gameplay::FirstPersonCameraRuntimeComponent>(Camera);
    const auto* Character = World.TryGet<physics::CharacterControllerComponent>(Player);
    REQUIRE(Rig != nullptr);
    REQUIRE(Look != nullptr);
    REQUIRE(Character != nullptr);
    CHECK(std::abs(Look->YawDeg.Value + 22.0f) < 0.01f);
    CHECK(Rig->LockMouse);
    CHECK(Session.Engine.GetCameraRigEngine().WantsMouseLock());

    // The camera sits at the player's eyes and looks along the new yaw.
    const auto* CameraTransform = World.TryGet<world::TransformComponent>(Camera);
    const auto* PlayerTransform = World.TryGet<world::TransformComponent>(Player);
    REQUIRE(CameraTransform != nullptr);
    REQUIRE(PlayerTransform != nullptr);
    CHECK(std::abs(CameraTransform->Position.Y - (PlayerTransform->Position.Y + 1.6)) < 1e-3);
    const core::Vec3 Forward = CameraTransform->GetForward();
    const f32 YawRad = core::ToRadians(Look->YawDeg).Value;
    const core::Vec3 ExpectedForward = core::YawForward(YawRad);
    CHECK(std::abs(Forward.x - ExpectedForward.x) < 1e-3f);
    CHECK(std::abs(Forward.z - ExpectedForward.z) < 1e-3f);

    // The game's input system (gameplay::ApplyPlayerCharacterInput) turns "forward" to the camera yaw on the next tick.
    REQUIRE(Session.Call("sim_step", {{"frames", 1}}).contains("result"));
    CHECK(std::abs(core::ToRadians(Look->YawDeg).Value - Character->ReferenceYawRad.Value) < 1e-5f);
}
