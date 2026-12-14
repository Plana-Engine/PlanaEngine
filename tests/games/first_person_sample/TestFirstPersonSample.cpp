#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "TestWorldQuery.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/Player.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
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
[[nodiscard]] plana::core::Json BuildFireInputs(plana::i32 Frames) {
    plana::core::Json Inputs = plana::core::Json::MakeArray();
    for (plana::i32 Frame = 0; Frame < Frames; ++Frame) {
        Inputs.PushBack(
            Frame % 2 == 0 ? plana::core::Json{{"actions", {"primary_action"}}} : plana::core::Json::MakeObject()
        );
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
        if (!Dispatcher.has_value()) {
            return plana::core::Json::MakeObject();
        }
        return Dispatcher->ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", Params},
        });
    }

    // The launchers and the live balls with their game values, read with world_query as an agent reads them.
    [[nodiscard]] plana::core::Json GameState() {
        using plana::core::Json;
        const plana::test::WorldQueryNames Names(
            Call("world_query", {{"include_components", false}})["result"]["entities"]
        );
        Json Launchers = Json::MakeArray();
        const Json LauncherEntities =
            Call("world_query", {{"with_components", {"ProjectileLauncher"}}})["result"]["entities"];
        for (const Json& Entity : LauncherEntities.Elements()) {
            const Json& Launcher = Entity["components"]["ProjectileLauncher"];
            Launchers.PushBack({
                {"name", Entity["name"]},
                {"enabled", Launcher["enabled"]},
                {"shots_fired", Launcher["shots_fired"]},
                {"cooldown_remaining_sec", Launcher["cooldown_remaining_sec"]},
            });
        }
        Json Projectiles = Json::MakeArray();
        const Json ProjectileEntities =
            Call("world_query", {{"with_components", {"Projectile", "Transform"}}})["result"]["entities"];
        for (const Json& Entity : ProjectileEntities.Elements()) {
            const Json& Projectile = Entity["components"]["Projectile"];
            if (Projectile["remaining_lifetime_sec"].AsF64().value_or(0.0) <= 0.0) {
                continue;
            }
            Projectiles.PushBack({
                {"name", Entity["name"]},
                {"launcher", Names.NameOf(Projectile["launcher"])},
                {"position", Entity["components"]["Transform"]["position"]},
                {"remaining_lifetime_sec", Projectile["remaining_lifetime_sec"]},
                {"first_hit", Names.NameOf(Projectile["first_hit"])},
            });
        }
        return Json{{"launchers", std::move(Launchers)}, {"projectiles", std::move(Projectiles)}};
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

    const core::Json Start = Session.Call("engine_state", {{"subsystem", "game"}});
    REQUIRE(Start.Contains("result"));
    CHECK(Start["result"]["active"] == "first_person_sample");
    const core::Json StartState = Session.GameState();
    REQUIRE(StartState["launchers"].Size() == 1u);
    CHECK(StartState["launchers"][0]["name"] == "Gun");
    CHECK(StartState["launchers"][0]["shots_fired"] == 0);
    CHECK(StartState["projectiles"].IsEmpty());

    // Let the blocks settle, then remember where the wall stands.
    REQUIRE(Session.Call("sim_step", {{"frames", 60}}).Contains("result"));
    const auto WallBefore = CaptureWallBlocks(World);
    REQUIRE(WallBefore.size() == 24u);

    // One shot straight ahead (+Z) at eye height: the wall is 10 m away.
    const core::Json Shot = Session.Call("sim_step", {{"frames", 1}, {"inputs", BuildFireInputs(1)}});
    REQUIRE(Shot.Contains("result"));
    const core::Json ShotState = Session.GameState();
    INFO("game state after the shot: " << core::ToCompactJsonText(ShotState));
    CHECK(ShotState["launchers"][0]["shots_fired"] == 1);
    REQUIRE(ShotState["projectiles"].Size() == 1u);
    CHECK(ShotState["projectiles"][0]["launcher"] == "Gun");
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

    const core::Json Flight = Session.Call("sim_step", {{"frames", 45}});
    REQUIRE(Flight.Contains("result"));
    const core::Json FlightState = Session.GameState();
    INFO("game state after the flight: " << core::ToCompactJsonText(FlightState));
    REQUIRE(FlightState["projectiles"].Size() == 1u);
    CHECK(FlightState["projectiles"][0]["first_hit"].AsString()->starts_with("WallBlock"));

    f64 LargestMoveM = 0.0;
    for (const auto& [Entity, Before] : WallBefore) {
        const auto* Transform = World.TryGet<world::TransformComponent>(Entity);
        REQUIRE(Transform != nullptr);
        LargestMoveM = std::max(LargestMoveM, std::sqrt(Transform->Position.DistanceSquaredTo(Before)));
    }
    CHECK(LargestMoveM > 0.1);
}

TEST_CASE(
    "First Person Sample: the gun is a prefab under the camera that holds its parts, muzzle flash and launcher",
    "[first_person_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    const world::EntityId Gun = World.FindEntityByName("Gun");
    REQUIRE(Camera.IsValid());
    REQUIRE(Gun.IsValid());
    CHECK(World.TryGet<games::first_person_sample::ProjectileLauncherComponent>(Camera) == nullptr);
    const auto* GunPrefab = World.TryGet<world::PrefabComponent>(Gun);
    REQUIRE(GunPrefab != nullptr);
    CHECK(GunPrefab->Path == games::first_person_sample::prefabs::FirstPersonGun());
    const auto* GunParent = World.TryGet<world::ChildOfComponent>(Gun);
    REQUIRE(GunParent != nullptr);
    CHECK(World.Resolve(GunParent->Parent) == Camera);

    // Every part, the muzzle flash included, hangs under the gun, and the launcher bursts that muzzle flash.
    for (const char* Part : {"GunSlide", "GunFrame", "GunGrip", "GunSight", "GunBarrel", "MuzzleFlash"}) {
        INFO("part " << Part);
        const world::EntityId PartEntity = World.FindEntityByName(Part);
        REQUIRE(PartEntity.IsValid());
        const auto* PartParent = World.TryGet<world::ChildOfComponent>(PartEntity);
        REQUIRE(PartParent != nullptr);
        CHECK(World.Resolve(PartParent->Parent) == Gun);
    }
    const auto* Launcher = World.TryGet<games::first_person_sample::ProjectileLauncherComponent>(Gun);
    REQUIRE(Launcher != nullptr);
    CHECK(World.Resolve(Launcher->MuzzleFlash) == World.FindEntityByName("MuzzleFlash"));
}

TEST_CASE("First Person Sample: a gun off its camera does not fire", "[first_person_sample][game_project]") {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const world::EntityId Gun = World.FindEntityByName("Gun");
    REQUIRE(Gun.IsValid());
    REQUIRE(World.Has<world::ChildOfComponent>(Gun));
    World.AddOrReplace<world::ChildOfComponent>(
        Gun,
        world::ChildOfComponent{.Parent = World.MakeRef(World.FindEntityByName("FirstPersonCharacter"))}
    );

    const core::Json Shot = Session.Call("sim_step", {{"frames", 2}, {"inputs", BuildFireInputs(2)}});
    REQUIRE(Shot.Contains("result"));
    const core::Json ShotState = Session.GameState();
    CHECK(ShotState["launchers"][0]["shots_fired"] == 0);
    CHECK(ShotState["projectiles"].IsEmpty());
}

TEST_CASE("First Person Sample: balls expire and the live count stays capped", "[first_person_sample][game_project]") {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const world::EntityId Gun = World.FindEntityByName("Gun");
    REQUIRE(Gun.IsValid());
    auto* Launcher = World.TryGet<games::first_person_sample::ProjectileLauncherComponent>(Gun);
    REQUIRE(Launcher != nullptr);
    Launcher->FireIntervalSec = 0.0f;
    Launcher->MaxLiveProjectiles = 2;
    Launcher->ProjectileLifetimeSec = 0.5f;

    // Three presses on frames 0, 2 and 4: the oldest ball makes room for the third.
    const core::Json Burst = Session.Call("sim_step", {{"frames", 6}, {"inputs", BuildFireInputs(6)}});
    REQUIRE(Burst.Contains("result"));
    const core::Json BurstState = Session.GameState();
    INFO("game state after the burst: " << core::ToCompactJsonText(BurstState));
    CHECK(BurstState["launchers"][0]["shots_fired"] == 3);
    CHECK(BurstState["projectiles"].Size() == 2u);

    // 0.5 s later every ball is gone.
    const core::Json Later = Session.Call("sim_step", {{"frames", 40}});
    REQUIRE(Later.Contains("result"));
    CHECK(Session.GameState()["projectiles"].IsEmpty());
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
    const world::EntityId Player = World.FindEntityByName("FirstPersonCharacter");
    REQUIRE(Camera.IsValid());
    REQUIRE(Player.IsValid());

    // Mouse right by 100 units: the profile turns 0.22 degrees per unit, and right is negative yaw.
    REQUIRE(Session
                .Call(
                    "sim_step",
                    {{"frames", 1}, {"inputs", core::Json::MakeArray({core::Json{{"look_delta", {100.0f, 0.0f}}}})}}
                )
                .Contains("result"));
    const auto* Rig = World.TryGet<gameplay::FirstPersonCameraComponent>(Camera);
    const auto* Look = World.TryGet<gameplay::FirstPersonCameraRuntimeComponent>(Camera);
    const auto* MoveIntent = World.TryGet<physics::CharacterMoveInputComponent>(Player);
    REQUIRE(Rig != nullptr);
    REQUIRE(Look != nullptr);
    REQUIRE(MoveIntent != nullptr);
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
    REQUIRE(Session.Call("sim_step", {{"frames", 1}}).Contains("result"));
    CHECK(std::abs(core::ToRadians(Look->YawDeg).Value - MoveIntent->ReferenceYawRad.Value) < 1e-5f);
}

TEST_CASE(
    "First Person Sample: in a scene without a PlayerStart the player controls nothing",
    "[first_person_sample][game_project][player]"
) {
    using namespace plana;
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    // A scene with no PlayerStart (a stage to watch, like a dance scene): it loads, and the joined player gets no
    // character and no assert.
    games::first_person_sample::FirstPersonSampleModule Module;
    runtime::RuntimeConfig Config = MakeSampleConfig(Module);
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    const auto* const Player = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
    REQUIRE(Player != nullptr);
    CHECK_FALSE(World.Resolve(Player->Controlled).IsValid());
    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK_FALSE(World.Resolve(Player->Controlled).IsValid());

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "First Person Sample: the crosshair image is cooked with the game",
    "[first_person_sample][game_project][ui]"
) {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    games::first_person_sample::FirstPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    // The runtime reads the game's own manifest (game://cooked/asset_manifest.json) after the engine's.
    asset::AssetManager& Assets = Engine.GetAssetManager();
    const asset::TextureLease Crosshair = Assets.LoadTextureSync("game://ui/crosshair");
    const asset::TextureAssetPtr Image = Assets.GetTexture(Crosshair);
    REQUIRE(Image != nullptr);
    CHECK(Image->Header.Width == 64u);
    CHECK(Image->Header.Height == 64u);
    Engine.Shutdown();
}

TEST_CASE(
    "First Person Sample: the crosshair opens with the player and stays one screen across scene loads",
    "[first_person_sample][game_project][ui]"
) {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    constexpr std::string_view ScenePath = "game://scenes/first_person_sample.scene.json";
    games::first_person_sample::FirstPersonSampleModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-first-person-crosshair", ScenePath, 640, 360);
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the First Person Sample crosshair test");
    }
    const std::vector<std::string> CrosshairOnly{"game://ui/crosshair.ui.json"};
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(2) == 2u);
    REQUIRE(Engine.GetUi() != nullptr);
    CHECK(Engine.GetUi()->GetOpenScreens() == CrosshairOnly);

    // The crosshair sits in the middle of the screen.
    world::World& UiEntities = Engine.GetUi()->GetWorld();
    const auto* Crosshair = UiEntities.TryGet<ui::NodeRuntimeComponent>(UiEntities.FindEntityByName("crosshair"));
    REQUIRE(Crosshair != nullptr);
    const core::Vec2 Center = Crosshair->PositionPixels + Crosshair->SizePixels * 0.5f;
    CHECK(std::abs(Center.x - 320.0f) < 0.5f);
    CHECK(std::abs(Center.y - 180.0f) < 0.5f);
    CHECK(Crosshair->SizePixels.x > 0.0f);

    // The player joins again in the reloaded scene and asks for the crosshair again: it stays the one screen.
    REQUIRE(Engine.LoadScene(ScenePath));
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(Engine.GetUi()->GetOpenScreens() == CrosshairOnly);
    Engine.Shutdown();
}
