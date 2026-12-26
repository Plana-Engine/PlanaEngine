#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "PlayerInputGameModule.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestPhysicsSync.h"
#include "TestRuntimeConfig.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

constexpr std::string_view ShowcaseScene = "game://scenes/humanoid_showcase.scene.json";

[[nodiscard]] plana::runtime::RuntimeConfig MakeHeadlessConfig(const char* InstanceName, std::string_view ScenePath) {
    plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig(InstanceName, ScenePath);
    Config.WorkerThreads = 2;
    return Config;
}

[[nodiscard]] std::vector<plana::platform::InputFrame> BuildDeterministic1000FrameScript() {
    using namespace plana;

    std::vector<platform::InputFrame> Script(1000);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;

        if (Index < 35u) {
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Index == 10u) {
                Frame.SetKeyDown(platform::KeyCode::Space, true);
            }
        } else if (Index >= 120u && Index < 300u) {
            Frame.MoveAxis = core::Vec2{0.2f, 1.0f};
        } else if (Index >= 795u && Index < 940u) {
            Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
            Frame.SetKeyDown(platform::KeyCode::LeftShift, true);
        } else if (Index >= 940u) {
            Frame.SetKeyDown(platform::KeyCode::LeftControl, true);
        }
    }
    return Script;
}

}  // namespace

TEST_CASE("1000-frame headless deterministic character + collision replay (0.0 error)", "[physics][determinism]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const std::vector<platform::InputFrame> Script = BuildDeterministic1000FrameScript();
    REQUIRE(Script.size() == 1000u);

    const auto RunInstance = [&](const char* Name, runtime::Runtime& OutEngine) {
        runtime::RuntimeConfig Config = MakeHeadlessConfig(Name, ShowcaseScene);
        Config.RandomSeed = 0x504C414E415F4D34ULL;
        Config.WorkerThreads = 4;

        REQUIRE(plana::test::StartPlayerInputGame(OutEngine, Config));
        for (const platform::InputFrame& Frame : Script) {
            OutEngine.GetPlatform().InjectInput(Frame);
            REQUIRE(OutEngine.StepFrame());
        }
    };

    runtime::Runtime EngineA;
    runtime::Runtime EngineB;
    RunInstance("plana-det-A", EngineA);
    RunInstance("plana-det-B", EngineB);

    const world::World& WorldA = EngineA.GetWorld();
    const world::World& WorldB = EngineB.GetWorld();
    const std::vector<world::EntityId> EntitiesA = WorldA.GetAliveEntitiesSorted();
    const std::vector<world::EntityId> EntitiesB = WorldB.GetAliveEntitiesSorted();
    REQUIRE(EntitiesA.size() == EntitiesB.size());

    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    REQUIRE(HeroA.IsValid());
    CHECK(
        WorldA.Get<world::TransformComponent>(HeroA).Position.DistanceSquaredTo(core::WorldPosition64{0.82, 0.0, 0.0}) >
        4.0
    );

    f64 MaxPositionError = 0.0;
    f32 MaxRotationError = 0.0f;
    f32 MaxVelocityError = 0.0f;

    for (usize Index = 0; Index < EntitiesA.size(); ++Index) {
        const world::EntityId EntityA = EntitiesA[Index];
        const world::EntityId EntityB = EntitiesB[Index];
        REQUIRE(EntityA == EntityB);

        const auto* TransformA = WorldA.TryGet<world::TransformComponent>(EntityA);
        const auto* TransformB = WorldB.TryGet<world::TransformComponent>(EntityB);
        REQUIRE((TransformA != nullptr) == (TransformB != nullptr));
        if (TransformA != nullptr && TransformB != nullptr) {
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.X - TransformB->Position.X));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Y - TransformB->Position.Y));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Z - TransformB->Position.Z));

            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.w - TransformB->Rotation.w));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.x - TransformB->Rotation.x));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.y - TransformB->Rotation.y));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.z - TransformB->Rotation.z));
        }

        const auto* RigidBodyA = WorldA.TryGet<physics::RigidBodyRuntimeComponent>(EntityA);
        const auto* RigidBodyB = WorldB.TryGet<physics::RigidBodyRuntimeComponent>(EntityB);
        if (RigidBodyA != nullptr && RigidBodyB != nullptr) {
            const core::Vec3 LinearDifference = glm::abs(RigidBodyA->LinearVelocityMps - RigidBodyB->LinearVelocityMps);
            const core::Vec3 AngularDifference =
                glm::abs(RigidBodyA->AngularVelocityRadPerSec - RigidBodyB->AngularVelocityRadPerSec);
            MaxVelocityError = std::max(
                {MaxVelocityError,
                 LinearDifference.x,
                 LinearDifference.y,
                 LinearDifference.z,
                 AngularDifference.x,
                 AngularDifference.y,
                 AngularDifference.z}
            );
        }

        const auto* CharacterA = WorldA.TryGet<physics::CharacterControllerRuntimeComponent>(EntityA);
        const auto* CharacterB = WorldB.TryGet<physics::CharacterControllerRuntimeComponent>(EntityB);
        if (CharacterA != nullptr && CharacterB != nullptr) {
            CHECK(CharacterA->State == CharacterB->State);
            CHECK(CharacterA->VelocityMps == CharacterB->VelocityMps);
            CHECK(CharacterA->HorizontalSpeedMps == CharacterB->HorizontalSpeedMps);
        }
    }

    CHECK(MaxPositionError == 0.0);
    CHECK(MaxRotationError == 0.0f);
    CHECK(MaxVelocityError == 0.0f);

    EngineA.Shutdown();
    EngineB.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Character scene physics debug draw renders without validation errors", "[physics][render]") {
    using namespace plana;

    runtime::RuntimeConfig Config = MakeHeadlessConfig("plana-physics-debug-draw", ShowcaseScene);
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    runtime::Runtime Engine;
    if (!plana::test::StartPlayerInputGame(Engine, Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping physics debug draw render test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    REQUIRE(Engine.PatchTuning(
        "debug_draw",
        core::Json{
            {"physics_colliders", true},
        }
    ));
    render::ImageRgba8 DebugCaptured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(DebugCaptured, true));
    CHECK(TargetRenderer->GetLastFrameStats().DebugLinesSubmitted > 20u);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "Physics lifecycle & edge-case guards: collider exclusion, externally controlled character, re-init",
    "[physics]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs, &Assets);
    Physics.Shutdown();
    Physics.Initialize(Jobs, &Assets);

    world::World World;
    physics::PhysicsWorld::RegisterComponents(World);

    const world::EntityId Floor = World.Spawn("Floor");
    World.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    auto& FloorCollider = World.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtentsM = core::Vec3{200.0f, 0.5f, 200.0f};

    const world::EntityId Driver = World.Spawn("TestDriver");
    World.AddOrReplace<world::TransformComponent>(
        Driver,
        world::TransformComponent{.Position = core::WorldPosition64{-1.6, 0.95, 0.0}}
    );
    World.AddOrReplace<physics::CharacterControllerComponent>(Driver);
    auto& RedundantCollider = World.AddOrReplace<physics::ColliderComponent>(Driver);
    RedundantCollider.Shape = physics::ColliderShapeKind::Capsule;

    for (plana::i32 Tick = 0; Tick < 30; ++Tick) {
        plana::test::SyncPhysicsFromWorld(Physics, World, 1.0 / 60.0);
        plana::test::StepPhysics(Physics, World, 1.0 / 60.0);
        plana::test::SyncPhysicsToWorld(Physics, World);
    }

    // Floor (1) + Character native inner body (1) = 2 total Jolt bodies (no 3rd leaked standalone collider).
    CHECK(Physics.GetTotalBodyCount() == 2u);

    const core::WorldPosition64 OnFootDriverPosition = World.Get<world::TransformComponent>(Driver).Position;
    physics::RaycastQuery CharacterRay{};
    CharacterRay.Origin = OnFootDriverPosition.Translated(core::Vec3{0.0f, 0.9f, -2.0f});
    CharacterRay.Direction = core::Vec3{0.0f, 0.0f, 1.0f};
    CharacterRay.MaxDistance = 5.0;
    CharacterRay.Filter.LayerMask = Physics.LayerBit(physics::CharacterPhysicsLayer);
    CHECK(Physics.RaycastClosest(CharacterRay).Entity == Driver);

    const world::EntityId ZoneTrigger = World.Spawn("ZoneTrigger");
    World.AddOrReplace<world::TransformComponent>(
        ZoneTrigger,
        world::TransformComponent{.Position = OnFootDriverPosition.Translated(core::Vec3{0.0f, 0.9f, 0.0f})}
    );
    auto& TriggerCollider = World.AddOrReplace<physics::ColliderComponent>(ZoneTrigger);
    TriggerCollider.Shape = physics::ColliderShapeKind::Box;
    TriggerCollider.HalfExtentsM = core::Vec3{1.0f, 1.0f, 1.0f};
    World.AddOrReplace<physics::SensorComponent>(ZoneTrigger);

    World.ClearMessages();
    plana::test::SyncPhysicsFromWorld(Physics, World, 1.0 / 60.0);
    plana::test::StepPhysics(Physics, World, 1.0 / 60.0);
    plana::test::SyncPhysicsToWorld(Physics, World);
    bool SawCharacterTrigger = false;
    for (const physics::SensorEnteredMessage& Entered : World.ReadMessages<physics::SensorEnteredMessage>()) {
        SawCharacterTrigger = SawCharacterTrigger ||
            (World.Resolve(Entered.Sensor) == ZoneTrigger && World.Resolve(Entered.Other) == Driver);
    }
    CHECK(SawCharacterTrigger);
    REQUIRE(World.IsAlive(ZoneTrigger));
    World.Despawn(ZoneTrigger);

    const core::Json PhysicsInspect = Physics.Inspect(World);
    REQUIRE(PhysicsInspect["tracked_characters"] == 1u);
    REQUIRE(PhysicsInspect["characters"].Size() == 1u);
    CHECK(PhysicsInspect["characters"][0]["state"] == "Grounded");

    World.AddOrReplace<physics::CharacterExternalControlComponent>(Driver);
    plana::test::SyncPhysicsFromWorld(Physics, World, 1.0 / 60.0);
    plana::test::StepPhysics(Physics, World, 1.0 / 60.0);
    plana::test::SyncPhysicsToWorld(Physics, World);
    const core::WorldPosition64 SeatedDriverPosition = World.Get<world::TransformComponent>(Driver).Position;
    CharacterRay.Origin = SeatedDriverPosition.Translated(core::Vec3{0.0f, 0.5f, -3.0f});
    CHECK_FALSE(Physics.RaycastClosest(CharacterRay).Hit);

    REQUIRE(World.IsAlive(Driver));
    World.Despawn(Driver);
    plana::test::SyncPhysicsFromWorld(Physics, World, 1.0 / 60.0);
    plana::test::StepPhysics(Physics, World, 1.0 / 60.0);
    plana::test::SyncPhysicsToWorld(Physics, World);
    CHECK(Physics.GetTotalBodyCount() == 1u);

    Physics.Shutdown();
    Assets.Shutdown();
    Jobs.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("A character pushes another one ahead of it and walks through one that collides with none", "[physics]") {
    using namespace plana;
    const test::ScopedConsoleSilence Silence;
    const auto StandingAheadM = [](bool Blocks) {
        core::JobSystem Jobs;
        Jobs.Initialize(2);
        physics::PhysicsWorld Physics;
        Physics.Initialize(Jobs, nullptr);
        world::World World;
        physics::PhysicsWorld::RegisterComponents(World);
        const world::EntityId Floor = World.Spawn("Floor");
        World.AddOrReplace<world::TransformComponent>(
            Floor,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, -0.5, 0.0}}
        );
        World.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = core::Vec3{50.0f, 0.5f, 50.0f};
        const auto SpawnCharacter = [&World](const char* Name, f64 Z) {
            const world::EntityId Character = World.Spawn(Name);
            World.AddOrReplace<world::TransformComponent>(
                Character,
                world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, Z}}
            );
            World.AddOrReplace<physics::CharacterControllerComponent>(Character);
            return Character;
        };
        const world::EntityId Walker = SpawnCharacter("Walker", 0.0);
        const world::EntityId Standing = SpawnCharacter("Standing", -1.5);
        World.Get<physics::CharacterControllerComponent>(Standing).CollidesWithCharacters = Blocks;
        World.AddOrReplace<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};
        for (i32 Tick = 0; Tick < 150; ++Tick) {
            test::SyncPhysicsFromWorld(Physics, World, 1.0 / 60.0);
            test::StepPhysics(Physics, World, 1.0 / 60.0);
            test::SyncPhysicsToWorld(Physics, World);
        }
        const f64 AheadM = World.Get<world::TransformComponent>(Walker).Position.Z -
            World.Get<world::TransformComponent>(Standing).Position.Z;
        Physics.Shutdown();
        Jobs.Shutdown();
        return AheadM;
    };
    CHECK(StandingAheadM(true) > 0.5);
    CHECK(StandingAheadM(false) < -1.0);
}
