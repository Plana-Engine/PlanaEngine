#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "TestWorldQuery.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#if defined(PLANA_BUILD_EDITOR)
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/editor/EditorApp.h"
#endif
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

[[nodiscard]] plana::core::Json BuildFireInputs(plana::i32 Frames) {
    plana::core::Json Inputs = plana::core::Json::MakeArray();
    for (plana::i32 Frame = 0; Frame < Frames; ++Frame) {
        Inputs.PushBack(
            Frame % 2 == 0 ? plana::core::Json{{"actions", {"primary_action"}}} : plana::core::Json::MakeObject()
        );
    }
    return Inputs;
}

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
            if (Projectile["remaining_lifetime_sec"].AsF64().value_or(std::numeric_limits<plana::f64>::infinity()) <=
                0.0) {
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
    plana::agent::EditorCommandRegistry Commands{Engine};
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

    REQUIRE(Session.Call("sim_step", {{"frames", 60}}).Contains("result"));
    const auto WallBefore = CaptureWallBlocks(World);
    REQUIRE(WallBefore.size() == 24u);

    const core::Json Shot = Session.Call("sim_step", {{"frames", 1}, {"inputs", BuildFireInputs(1)}});
    REQUIRE(Shot.Contains("result"));
    const core::Json ShotState = Session.GameState();
    INFO("game state after the shot: " << core::ToCompactJsonText(ShotState));
    CHECK(ShotState["launchers"][0]["shots_fired"] == 1);
    REQUIRE(ShotState["projectiles"].Size() == 1u);
    CHECK(ShotState["projectiles"][0]["launcher"] == "Gun");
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
    "First Person Sample: the character owns the gun and the camera only shows its first-person model",
    "[first_person_sample][game_project]"
) {
    using namespace plana;
    namespace sample = games::first_person_sample;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    const world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    const world::EntityId Character = World.FindEntityByName("FirstPersonCharacter");
    const world::EntityId Gun = World.FindEntityByName("Gun");
    REQUIRE(Camera.IsValid());
    REQUIRE(Character.IsValid());
    REQUIRE(Gun.IsValid());
    CHECK(World.Resolve(World.Get<sample::WeaponHolderComponent>(Character).Equipped) == Gun);
    CHECK(World.Resolve(World.Get<world::ChildOfComponent>(Gun).Parent) == Character);
    CHECK(World.Has<sample::ProjectileLauncherComponent>(Gun));

    const world::EntityId Model = World.FindEntityByName("FirstPersonGun");
    REQUIRE(Model.IsValid());
    CHECK(World.Get<world::PrefabComponent>(Model).Path == sample::prefabs::FirstPersonGun());
    CHECK(World.Resolve(World.Get<world::ChildOfComponent>(Model).Parent) == Camera);
    CHECK(World.Resolve(World.Get<sample::FirstPersonModelComponent>(Model).Weapon) == Gun);
    CHECK_FALSE(World.Has<sample::ProjectileLauncherComponent>(Model));
    for (const char* Part : {"GunSlide", "GunFrame", "GunGrip", "GunSight", "GunBarrel", "MuzzleFlash"}) {
        INFO("part " << Part);
        const world::EntityId PartEntity = World.FindEntityByName(Part);
        REQUIRE(PartEntity.IsValid());
        CHECK(World.Resolve(World.Get<world::ChildOfComponent>(PartEntity).Parent) == Model);
    }
    CHECK(
        World.Resolve(World.Get<sample::FirstPersonModelComponent>(Model).MuzzleFlash) ==
        World.FindEntityByName("MuzzleFlash")
    );

    REQUIRE(Session.Engine.StepFrames(3) == 3u);
    usize ModelCount = 0;
    World.Each<sample::FirstPersonModelComponent>([&](world::EntityId, const sample::FirstPersonModelComponent&) {
        ++ModelCount;
    });
    CHECK(ModelCount == 1u);
}

TEST_CASE(
    "First Person Sample: a character without an equipped weapon shows no gun and does not fire",
    "[first_person_sample][game_project]"
) {
    using namespace plana;
    namespace sample = games::first_person_sample;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Character = World.FindEntityByName("FirstPersonCharacter");
    const world::EntityId Gun = World.FindEntityByName("Gun");

    World.Get<sample::WeaponHolderComponent>(Character).Equipped = {};
    REQUIRE(Session.Call("sim_step", {{"frames", 2}, {"inputs", BuildFireInputs(2)}}).Contains("result"));
    const core::Json Unarmed = Session.GameState();
    CHECK(Unarmed["launchers"][0]["shots_fired"] == 0);
    CHECK(Unarmed["projectiles"].IsEmpty());
    CHECK_FALSE(World.FindEntityByName("FirstPersonGun").IsValid());

    World.Get<sample::WeaponHolderComponent>(Character).Equipped = World.MakeRef(Gun);
    REQUIRE(Session.Call("sim_step", {{"frames", 1}, {"inputs", BuildFireInputs(1)}}).Contains("result"));
    CHECK(Session.GameState()["launchers"][0]["shots_fired"] == 1);
    CHECK(World.FindEntityByName("FirstPersonGun").IsValid());
}

TEST_CASE(
    "First Person Sample: a ball fired against a wall stays on the player's side of it",
    "[first_person_sample][game_project]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId Player = World.FindEntityByName("FirstPersonCharacter");
    const world::EntityId Wall = World.Spawn("Wall");
    constexpr f64 WallFaceZ = 19.0;
    World.AddOrReplace<world::TransformComponent>(
        Wall,
        world::TransformComponent{.Position = core::WorldPosition64{60.0, 10.0, WallFaceZ - 0.1}}
    );
    World.AddOrReplace<physics::ColliderComponent>(Wall).HalfExtentsM = core::Vec3{3.0f, 3.0f, 0.1f};
    const world::EntityId Floor = World.Spawn("Floor");
    World.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = core::WorldPosition64{60.0, 7.0, 20.0}}
    );
    World.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = core::Vec3{3.0f, 0.5f, 3.0f};
    World.SendRequest(
        physics::TeleportRequest{
            .Target = World.MakeRef(Player),
            .Position = core::WorldPosition64{60.0, 7.55, 20.0},
        }
    );
    // Walks up to the wall until it stops there.
    const core::Json Walk = core::Json{{"keys", {"KeyW"}}, {"repeat", 60}};
    REQUIRE(Session.Call("sim_step", {{"frames", 60}, {"inputs", core::Json::MakeArray({Walk})}}).Contains("result"));
    REQUIRE(World.Get<world::TransformComponent>(Player).Position.Z < WallFaceZ + 0.6);

    REQUIRE(Session.Call("sim_step", {{"frames", 1}, {"inputs", BuildFireInputs(1)}}).Contains("result"));
    const world::EntityId Ball = World.FindEntityByName("Projectile1");
    REQUIRE(Ball.IsValid());
    f64 FarthestZ = WallFaceZ + 1.0;
    for (i32 Tick = 0; Tick < 30 && World.IsAlive(Ball); ++Tick) {
        FarthestZ = std::min(FarthestZ, World.Get<world::TransformComponent>(Ball).Position.Z);
        REQUIRE(Session.Call("sim_step", {{"frames", 1}}).Contains("result"));
    }
    CHECK(FarthestZ > WallFaceZ);
}

TEST_CASE("First Person Sample: the gun goes away with its character", "[first_person_sample][game_project]") {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();

    World.GetCommands().Despawn(World.FindEntityByName("FirstPersonCharacter"));
    REQUIRE(Session.Engine.StepFrames(2) == 2u);
    CHECK_FALSE(World.FindEntityByName("Gun").IsValid());
    CHECK_FALSE(World.FindEntityByName("FirstPersonGun").IsValid());
    CHECK(World.FindEntityByName("PlayerCamera").IsValid());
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

    const core::Json Burst = Session.Call("sim_step", {{"frames", 6}, {"inputs", BuildFireInputs(6)}});
    REQUIRE(Burst.Contains("result"));
    const core::Json BurstState = Session.GameState();
    INFO("game state after the burst: " << core::ToCompactJsonText(BurstState));
    CHECK(BurstState["launchers"][0]["shots_fired"] == 3);
    CHECK(BurstState["projectiles"].Size() == 2u);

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
    CHECK(gameplay::WantsMouseLock(World));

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

    REQUIRE(Session.Call("sim_step", {{"frames", 1}}).Contains("result"));
    CHECK(std::abs(core::ToRadians(Look->YawDeg).Value - MoveIntent->ReferenceYawRad.Value) < 1e-5f);
}

TEST_CASE(
    "First Person Sample: with a first- and a third-person rig the character walks relative to the active one",
    "[first_person_sample][game_project][camera]"
) {
    using namespace plana;
    SampleSession Session;
    REQUIRE(Session.Initialized);
    world::World& World = Session.Engine.GetWorld();
    const world::EntityId FirstPerson = World.FindEntityByName("PlayerCamera");
    const world::EntityId Player = World.FindEntityByName("FirstPersonCharacter");
    REQUIRE(FirstPerson.IsValid());
    REQUIRE(Player.IsValid());

    const world::EntityId ThirdPerson = World.Spawn("ThirdPersonView");
    World.AddOrReplace<world::TransformComponent>(ThirdPerson);
    auto& ThirdPersonCamera = World.AddOrReplace<world::CameraComponent>(ThirdPerson);
    ThirdPersonCamera.Order = World.Get<world::CameraComponent>(FirstPerson).Order + 1;
    ThirdPersonCamera.BlendInSec = 0.3f;
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(ThirdPerson);
    World.SendRequest(
        gameplay::CameraAimRequest{
            .Camera = World.MakeRef(ThirdPerson),
            .YawDeg = core::Degrees{90.0f},
            .PitchDeg = core::Degrees{-10.0f},
        }
    );
    REQUIRE(Session.Call("sim_step", {{"frames", 2}}).Contains("result"));
    const auto* MoveIntent = World.TryGet<physics::CharacterMoveInputComponent>(Player);
    REQUIRE(MoveIntent != nullptr);
    CHECK(std::abs(MoveIntent->ReferenceYawRad.Value - core::ToRadians(core::Degrees{90.0f}).Value) < 1e-4f);

    World.Get<world::CameraComponent>(ThirdPerson).IsActive = false;
    REQUIRE(Session.Call("sim_step", {{"frames", 2}}).Contains("result"));
    const auto* Look = World.TryGet<gameplay::FirstPersonCameraRuntimeComponent>(FirstPerson);
    REQUIRE(Look != nullptr);
    CHECK(std::abs(MoveIntent->ReferenceYawRad.Value - core::ToRadians(Look->YawDeg).Value) < 1e-5f);
}

TEST_CASE(
    "First Person Sample: in a scene without a PlayerStart the player controls nothing",
    "[first_person_sample][game_project][player]"
) {
    using namespace plana;
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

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
    asset::AssetManager& Assets = Engine.GetAssetManager();
    const asset::TextureLease Crosshair = Assets.LoadTextureSync("game://ui/crosshair");
    const asset::TextureAssetPtr Image = Assets.GetTexture(Crosshair.Get());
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
    REQUIRE(Engine.TryGetUi() != nullptr);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == CrosshairOnly);

    world::World& UiEntities = Engine.TryGetUi()->GetWorld();
    const auto* Crosshair = UiEntities.TryGet<ui::NodeRuntimeComponent>(UiEntities.FindEntityByName("crosshair"));
    REQUIRE(Crosshair != nullptr);
    const core::Vec2 Center = Crosshair->PositionPixels + Crosshair->SizePixels * 0.5f;
    CHECK(std::abs(Center.x - 320.0f) < 0.5f);
    CHECK(std::abs(Center.y - 180.0f) < 0.5f);
    CHECK(Crosshair->SizePixels.x > 0.0f);
    CHECK(Engine.TryGetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    Engine.SetViewerCameraEnabled(true);
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.TryGetRenderer()->GetLastFrameStats().OverlayDrawCalls == 0u);
    Engine.SetViewerCameraEnabled(false);
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.TryGetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    Engine.GetWorld().SendRequest(gameplay::SceneLoadRequest{});
    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == CrosshairOnly);

    REQUIRE(Engine.LoadScene(ScenePath));
    CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == CrosshairOnly);
    Engine.Shutdown();
}

#if defined(PLANA_BUILD_EDITOR)
TEST_CASE(
    "First Person Sample: the crosshair follows the game camera through step, play, pause and stop",
    "[first_person_sample][editor][ui]"
) {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    constexpr std::string_view ScenePath = "game://scenes/first_person_sample.scene.json";
    games::first_person_sample::FirstPersonSampleModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-first-person-editor-ui", ScenePath, 960, 540);
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping First Person Sample Editor UI test");
    }

    agent::EditorCommandRegistry Commands(Engine);
    editor::EditorSession Session;
    REQUIRE(Session.Initialize(Commands, editor::EditorConfig{.StartPaused = true}));

    const auto HasScheduledPass = [&Engine](std::string_view PassName) {
        const core::Json Inspected = Engine.TryGetRenderer()->Inspect();
        for (const core::Json& Pass : Inspected["render_graph"]["scheduled_passes"].Elements()) {
            if (Pass["name"] == PassName) {
                return true;
            }
        }
        return false;
    };
    const std::vector<std::string> CrosshairOnly{"game://ui/crosshair.ui.json"};

    const auto CheckView = [&](editor::EditorPlayState Expected) {
        CHECK(Session.GetPlayState() == Expected);
        const bool Editing = Expected == editor::EditorPlayState::Editing;
        CHECK(Engine.GetViewerCameraInfo().Enabled == Editing);
        if (Editing) {
            CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
        } else {
            CHECK(Engine.TryGetUi()->GetOpenScreens() == CrosshairOnly);
        }
        CHECK(HasScheduledPass("GameUi2DPass") == !Editing);
    };

    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Editing);
    CHECK(HasScheduledPass("Overlay2DPass"));

    // Stepping a tick (F9) enters the paused game view.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::F9);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Paused);

    // Play (F8) shows the runtime crosshair in the 3D viewport.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::F8);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Playing);

    // Pause (F8) keeps the game view and its crosshair.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::F8);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Paused);

    // Stop (Shift+Escape) reopens the scene in Editing with all runtime UI closed.
    test::PressKey(Engine.GetPlatform(), platform::KeyCode::Escape, {platform::KeyCode::LeftShift});
    REQUIRE(Engine.StepFrames(2) == 2u);
    CheckView(editor::EditorPlayState::Editing);

    Session.Shutdown();
    Engine.Shutdown();
}
#endif
