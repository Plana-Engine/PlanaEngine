#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "PlayerInputGameModule.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/EngineTuningStore.h"
#include "plana/world/World.h"

// Engine character and camera-rig physics, run without any game rules.

namespace {

constexpr std::string_view ShowcaseScene = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";

[[nodiscard]] plana::runtime::RuntimeConfig MakeHeadlessConfig(const char* InstanceName, std::string_view ScenePath) {
    plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig(InstanceName, ScenePath);
    Config.WorkerThreads = 2;
    Config.GameModule = &plana::test::SharedPlayerInputGameModule();
    return Config;
}

// On-foot input for the 1,000-tick replay.
[[nodiscard]] std::vector<plana::platform::InputFrame> BuildDeterministic1000FrameScript() {
    using namespace plana;

    std::vector<platform::InputFrame> Script(1000);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;

        if (Index < 35u) {
            // Settle, look slightly right and jump on tick 10.
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Index == 10u) {
                Frame.SetKeyDown(platform::KeyCode::Space, true);
            }
        } else if (Index >= 120u && Index < 300u) {
            // Walk forward with a slight curve.
            Frame.MoveAxis = core::Vec2{0.2f, 1.0f};
        } else if (Index >= 795u && Index < 940u) {
            // Sprint and curve.
            Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
            Frame.SetKeyDown(platform::KeyCode::LeftShift, true);
        } else if (Index >= 940u) {
            // Crouch to rest.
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

        REQUIRE(OutEngine.Initialize(Config));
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

    // Sanity check that the scenario actually walked the player.
    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    REQUIRE(HeroA.IsValid());
    CHECK(
        WorldA.TryGet<world::TransformComponent>(HeroA)->Position.DistanceSquaredTo(
            core::WorldPosition64{-0.82, 0.0, 0.0}
        ) > 4.0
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
                glm::abs(RigidBodyA->AngularVelocityRad - RigidBodyB->AngularVelocityRad);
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
            CHECK(CharacterA->Velocity == CharacterB->Velocity);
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
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping physics debug draw render test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // Enable physics debug draw live and verify debug lines submit cleanly without validation errors.
    std::string PatchError;
    REQUIRE(Engine.GetEngineTuning().PatchFromJson(
        nlohmann::json{
            {"draw_physics_colliders", true},
            {"draw_physics_constraints", true},
        },
        PatchError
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
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    // 1. PhysicsWorld Initialize -> Shutdown -> Initialize cycle safety.
    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs, &Assets));
    Physics.Shutdown();
    REQUIRE(Physics.Initialize(Jobs, &Assets));

    world::World World;
    physics::PhysicsWorld::RegisterComponents(World);
    Physics.BindWorldLifecycle(World);

    // Static ground floor.
    const world::EntityId Floor = World.Spawn("Floor");
    World.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
    auto& FloorCollider = World.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtents = core::Vec3{200.0f, 0.5f, 200.0f};

    // A Character that ALSO carries a redundant ColliderComponent (mutual-exclusion test).
    const world::EntityId Driver = World.Spawn("TestDriver");
    World.AddOrReplace<world::TransformComponent>(Driver).Position = core::WorldPosition64{-1.6, 0.95, 0.0};
    auto& DriverCharacter = World.AddOrReplace<physics::CharacterControllerComponent>(Driver);
    // Redundant ColliderComponent on a CharacterController entity must NOT spawn a duplicate static
    // body or leak when external control toggles.
    auto& RedundantCollider = World.AddOrReplace<physics::ColliderComponent>(Driver);
    RedundantCollider.Shape = physics::ColliderShapeKind::Capsule;

    for (plana::i32 Tick = 0; Tick < 30; ++Tick) {
        Physics.SyncFromWorld(World, 1.0 / 60.0);
        Physics.Step(World, 1.0 / 60.0);
        Physics.SyncToWorld(World);
    }

    // Floor (1) + Character native inner body (1) = 2 total Jolt bodies (no 3rd leaked standalone collider).
    CHECK(Physics.GetTotalBodyCount() == 2u);

    const core::WorldPosition64 OnFootDriverPosition = World.TryGet<world::TransformComponent>(Driver)->Position;
    physics::RaycastQuery CharacterRay{};
    CharacterRay.Origin = OnFootDriverPosition.Translated(core::Vec3{0.0f, 0.9f, -2.0f});
    CharacterRay.Direction = core::Vec3{0.0f, 0.0f, 1.0f};
    CharacterRay.MaxDistance = 5.0;
    CharacterRay.LayerMask = physics::LayerBit(physics::PhysicsLayer::Character);
    CHECK(Physics.RaycastClosest(CharacterRay).Entity == Driver);

    // Static TriggerSensor volume must fire IsTriggerOverlap contact with active Character inner
    // body!
    const world::EntityId ZoneTrigger = World.Spawn("ZoneTrigger");
    World.AddOrReplace<world::TransformComponent>(ZoneTrigger).Position =
        OnFootDriverPosition.Translated(core::Vec3{0.0f, 0.9f, 0.0f});
    auto& TriggerCollider = World.AddOrReplace<physics::ColliderComponent>(ZoneTrigger);
    TriggerCollider.Shape = physics::ColliderShapeKind::Box;
    TriggerCollider.HalfExtents = core::Vec3{1.0f, 1.0f, 1.0f};
    TriggerCollider.IsTrigger = true;

    World.ClearMessages();
    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);
    bool SawCharacterTrigger = false;
    for (const physics::CollisionMessage& Contact : World.ReadMessages<physics::CollisionMessage>()) {
        if (Contact.IsTriggerOverlap &&
            ((Contact.EntityA == Driver && Contact.EntityB == ZoneTrigger) ||
             (Contact.EntityA == ZoneTrigger && Contact.EntityB == Driver))) {
            SawCharacterTrigger = true;
        }
    }
    CHECK(SawCharacterTrigger);
    REQUIRE(World.Despawn(ZoneTrigger));

    // Verify Inspect() reports live character state ("Grounded"), never "Unknown".
    const nlohmann::json PhysicsInspect = Physics.Inspect();
    REQUIRE(PhysicsInspect["tracked_characters"].get<u64>() == 1u);
    REQUIRE(PhysicsInspect["characters"].size() == 1u);
    CHECK(PhysicsInspect["characters"][0]["state"] == "Grounded");

    // 2. While ExternalControlActive is enabled (e.g. a cutscene or a seat), native inner body
    // switches to EmptyShape so Character-layer raycasts pass cleanly through without hitting
    // the hidden occupant.
    DriverCharacter.ExternalControlActive = true;
    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);
    const core::WorldPosition64 SeatedDriverPosition = World.TryGet<world::TransformComponent>(Driver)->Position;
    CharacterRay.Origin = SeatedDriverPosition.Translated(core::Vec3{0.0f, 0.5f, -3.0f});
    CHECK_FALSE(Physics.RaycastClosest(CharacterRay).Hit);

    REQUIRE(World.Despawn(Driver));
    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);
    CHECK(Physics.GetTotalBodyCount() == 1u);

    // 3. Bidirectional WorldLifecycleSubscription safety: both subscriber-first and World-first
    // destruction orders must detach cleanly with zero dangling callbacks.
    {
        auto ScopedPhysics = std::make_unique<physics::PhysicsWorld>();
        ScopedPhysics->BindWorldLifecycle(World);
        ScopedPhysics.reset();
        const world::EntityId Ephemeral = World.Spawn("AfterPhysicsDeath");
        CHECK(World.Despawn(Ephemeral));
    }
    {
        auto ScopedWorld = std::make_unique<world::World>();
        physics::PhysicsWorld OutlivingPhysics;
        OutlivingPhysics.BindWorldLifecycle(*ScopedWorld);
        ScopedWorld.reset();
    }

    Physics.Shutdown();
    Assets.Shutdown();
    Jobs.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
