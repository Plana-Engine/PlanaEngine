#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "PhysicsWriteKey.h"
#include "PlayerInputGameModule.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

// What physics wrote for Entity, looked up each time (adding or removing a component moves pool storage).
const plana::physics::RagdollRuntimeComponent& RagdollRunOf(
    const plana::world::World& WorldRef,
    plana::world::EntityId Entity
) {
    static const plana::physics::RagdollRuntimeComponent NotSimulated{};
    const auto* Run = WorldRef.TryGet<plana::physics::RagdollRuntimeComponent>(Entity);
    return Run != nullptr ? *Run : NotSimulated;
}

const plana::physics::CharacterControllerRuntimeComponent& CharacterRunOf(
    const plana::world::World& WorldRef,
    plana::world::EntityId Entity
) {
    static const plana::physics::CharacterControllerRuntimeComponent NotSimulated{};
    const auto* Run = WorldRef.TryGet<plana::physics::CharacterControllerRuntimeComponent>(Entity);
    return Run != nullptr ? *Run : NotSimulated;
}

[[nodiscard]] std::vector<plana::platform::InputFrame> BuildDeterministic1000FrameScript() {
    using namespace plana;

    std::vector<platform::InputFrame> Script(1000);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;

        if (Index < 120u) {
            // Diagonal 2D BlendSpace strafing + slight camera pan.
            Frame.MoveAxis = core::Vec2{0.75f, 0.85f};
            Frame.LookDelta = core::Vec2{0.25f, 0.0f};
        } else if (Index >= 120u && Index < 210u) {
            // Reverse + left strafe transition + jump on tick 140.
            Frame.MoveAxis = core::Vec2{-0.65f, -0.80f};
            if (Index == 140u) {
                Frame.SetKeyDown(platform::KeyCode::Space, true);
            }
        } else if (Index >= 620u && Index < 910u) {
            // Post-ragdoll-recovery sprint & curve!
            Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
            Frame.SetKeyDown(platform::KeyCode::LeftShift, true);
        } else if (Index >= 910u) {
            Frame.SetKeyDown(platform::KeyCode::LeftControl, true);
        }
    }
    return Script;
}

}  // namespace

TEST_CASE(
    "Ragdoll anatomical T-pose elbow hinge limits & rig-independent prone/supine GetUp on MPFB2 and VRM",
    "[physics][ragdoll]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-ragdoll-axes";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.GameModule = &plana::test::SharedPlayerInputGameModule();
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(8) == 8ULL);

    world::World& W = Engine.GetWorld();
    physics::PhysicsWorld& Physics = Engine.GetPhysicsWorld();

    physics::RagdollTuningParams QuickRecover = Physics.GetRagdollTuning().GetProfile("default");
    QuickRecover.MinActiveDurationSec = 0.30f;
    QuickRecover.SettleRequiredDurationSec = 0.25f;
    QuickRecover.GetUpDurationSec = 0.35f;
    Physics.GetRagdollTuning().SetProfile("quick_recover", QuickRecover);

    const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
    const world::EntityId Bravo = W.FindEntityByName("Mannequin");
    REQUIRE(Hero.IsValid());
    REQUIRE(Bravo.IsValid());

    const auto VerifyElbowLimitsAndProneSupine = [&](world::EntityId Entity, f64 BaseX) {
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Entity);
        REQUIRE(Avatar != nullptr);
        const f32 MaxElbowRad = core::ToRadians(QuickRecover.ElbowMaxBendDeg).Value;
        const core::Quat InverseLUpperT =
            glm::inverse(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::LeftUpperArm)].TPoseModelRotation);
        const core::Quat InverseLLowerT =
            glm::inverse(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::LeftLowerArm)].TPoseModelRotation);
        const core::Quat InverseRUpperT =
            glm::inverse(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::RightUpperArm)].TPoseModelRotation);
        const core::Quat InverseRLowerT =
            glm::inverse(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::RightLowerArm)].TPoseModelRotation);

        auto* Ragdoll = W.TryGet<physics::RagdollComponent>(Entity);
        const auto* Transform = W.TryGet<world::TransformComponent>(Entity);
        REQUIRE(Ragdoll != nullptr);
        REQUIRE(Transform != nullptr);
        Ragdoll->TuningProfile = "quick_recover";
        Ragdoll->AutoRecoverWhenSettled = true;

        // Case A: Forward push (-Z) from upright facing -Z -> must land prone (RecoveringFront)
        // with upright yaw still facing -Z, and elbow bend/twist strictly bounded throughout!
        W.SendRequest(
            physics::TeleportRequest{
                .Target = W.MakeRef(Entity),
                .Position = core::WorldPosition64{BaseX, 0.05, -8.0},
                .Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
            }
        );
        if (auto* CharacterRun =
                W.TryGet<physics::CharacterControllerRuntimeComponent>(physics::PhysicsWrite, Entity)) {
            CharacterRun->State = physics::CharacterMovementState::Grounded;
            CharacterRun->VelocityMps = core::Vec3{0.0f, 0.0f, 0.0f};
        }
        REQUIRE(Engine.StepFrames(4) == 4ULL);

        W.SendRequest(
            physics::RagdollActivateRequest{.Target = W.MakeRef(Entity), .ImpulseNs = core::Vec3{0.0f, 20.0f, -260.0f}}
        );

        f32 MaxLeftBendRad = 0.0f;
        f32 MinLeftBendRad = 0.0f;
        f32 MaxOutOfPlaneDeflection = 0.0f;
        f32 MaxForearmTwistSin = 0.0f;
        physics::RagdollState ObservedRecoveryA = physics::RagdollState::Inactive;

        for (plana::i32 Tick = 0; Tick < 240; ++Tick) {
            REQUIRE(Engine.StepFrame());
            const auto Poses = Physics.FindRagdollLimbPoses(Entity);
            if (Poses.size() == physics::RagdollLimbCount) {
                const core::Quat LUpperCanonical = glm::normalize(Poses[3].WorldRotation * InverseLUpperT);
                const core::Quat LLowerCanonical = glm::normalize(Poses[4].WorldRotation * InverseLLowerT);
                const core::Quat RelativeL = glm::normalize(glm::inverse(LUpperCanonical) * LLowerCanonical);

                // In canonical T-pose (facing -Z), left forearm axis is -X and flexion rotates -X -> -Z around -Y.
                const core::Vec3 ForearmDirection = RelativeL * core::Vec3{-1.0f, 0.0f, 0.0f};
                const f32 BendRad = std::atan2(-ForearmDirection.z, -ForearmDirection.x);
                MaxLeftBendRad = std::max(MaxLeftBendRad, BendRad);
                MinLeftBendRad = std::min(MinLeftBendRad, BendRad);
                MaxOutOfPlaneDeflection = std::max(MaxOutOfPlaneDeflection, std::abs(ForearmDirection.y));

                // Undo pure flexion around -Y and measure residual forearm axial twist around the forearm (X).
                const core::Quat PureFlex = glm::angleAxis(BendRad, core::Vec3{0.0f, -1.0f, 0.0f});
                const core::Quat ResidualTwist = glm::normalize(glm::inverse(PureFlex) * RelativeL);
                const core::Vec3 TwistedUp = ResidualTwist * core::Vec3{0.0f, 1.0f, 0.0f};
                MaxForearmTwistSin = std::max(MaxForearmTwistSin, std::abs(TwistedUp.z));

                const core::Quat RUpperCanonical = glm::normalize(Poses[5].WorldRotation * InverseRUpperT);
                const core::Quat RLowerCanonical = glm::normalize(Poses[6].WorldRotation * InverseRLowerT);
                const core::Quat RelativeR = glm::normalize(glm::inverse(RUpperCanonical) * RLowerCanonical);
                const core::Vec3 RForearmDirection = RelativeR * core::Vec3{1.0f, 0.0f, 0.0f};
                const f32 RBendRad = std::atan2(-RForearmDirection.z, RForearmDirection.x);
                CHECK(RBendRad >= core::ToRadians(QuickRecover.HingeMinAngleDeg - core::Degrees{8.0f}).Value);
                CHECK(RBendRad <= MaxElbowRad + glm::radians(8.0f));
            }
            if (RagdollRunOf(W, Entity).IsRecovering() && ObservedRecoveryA == physics::RagdollState::Inactive) {
                ObservedRecoveryA = RagdollRunOf(W, Entity).State;
                const core::Vec3 StandForward = Transform->Rotation * core::Axis::Forward;
                CHECK(StandForward.z < -0.70f);
            }
            if (ObservedRecoveryA != physics::RagdollState::Inactive &&
                RagdollRunOf(W, Entity).State == physics::RagdollState::Inactive) {
                break;
            }
        }

        CHECK(MinLeftBendRad >= core::ToRadians(QuickRecover.HingeMinAngleDeg - core::Degrees{8.0f}).Value);
        CHECK(MaxLeftBendRad <= MaxElbowRad + glm::radians(8.0f));
        CHECK(MaxOutOfPlaneDeflection < 0.18f);
        CHECK(MaxForearmTwistSin < 0.20f);
        CHECK(ObservedRecoveryA == physics::RagdollState::RecoveringFront);

        // Wait until fully back to Inactive/Grounded, then test Case B: Backward push (+Z) ->
        // must land supine (RecoveringBack) while STILL facing -Z!
        REQUIRE(Engine.StepFrames(30) == 30ULL);
        W.SendRequest(
            physics::TeleportRequest{
                .Target = W.MakeRef(Entity),
                .Position = core::WorldPosition64{BaseX, 0.05, -8.0},
                .Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
            }
        );
        if (auto* CharacterRun =
                W.TryGet<physics::CharacterControllerRuntimeComponent>(physics::PhysicsWrite, Entity)) {
            CharacterRun->State = physics::CharacterMovementState::Grounded;
            CharacterRun->VelocityMps = core::Vec3{0.0f, 0.0f, 0.0f};
        }
        REQUIRE(Engine.StepFrames(4) == 4ULL);

        W.SendRequest(
            physics::RagdollActivateRequest{.Target = W.MakeRef(Entity), .ImpulseNs = core::Vec3{0.0f, 20.0f, 260.0f}}
        );

        physics::RagdollState ObservedRecoveryB = physics::RagdollState::Inactive;
        for (plana::i32 Tick = 0; Tick < 240; ++Tick) {
            REQUIRE(Engine.StepFrame());
            if (RagdollRunOf(W, Entity).IsRecovering() && ObservedRecoveryB == physics::RagdollState::Inactive) {
                ObservedRecoveryB = RagdollRunOf(W, Entity).State;
                const core::Vec3 StandForward = Transform->Rotation * core::Axis::Forward;
                CHECK(StandForward.z < -0.70f);
            }
            if (ObservedRecoveryB != physics::RagdollState::Inactive &&
                RagdollRunOf(W, Entity).State == physics::RagdollState::Inactive) {
                break;
            }
        }
        CHECK(ObservedRecoveryB == physics::RagdollState::RecoveringBack);
    };

    VerifyElbowLimitsAndProneSupine(Hero, 4.0);
    VerifyElbowLimitsAndProneSupine(Bravo, -4.0);

    Engine.Shutdown();
}

TEST_CASE("Hitbox query layer, impact-triggered Jolt Ragdoll, & settled Get-Up recovery", "[physics][ragdoll]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-ragdoll";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.GameModule = &plana::test::SharedPlayerInputGameModule();
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(6) == 6ULL);

    world::World& WorldRef = Engine.GetWorld();
    physics::PhysicsWorld& Physics = Engine.GetPhysicsWorld();

    // 1. Verify PhysicsLayer::Hitbox responds to explicit Hitbox raycasts while never blocking
    // rigid-body simulation or StaticWorld/Character queries!
    const world::EntityId HitboxEntity = WorldRef.Spawn("HeadHitbox");
    WorldRef.AddOrReplace<world::TransformComponent>(HitboxEntity).Position = core::WorldPosition64{-8.0, 2.0, 0.0};
    auto& HitboxRigidBody = WorldRef.AddOrReplace<physics::RigidBodyComponent>(HitboxEntity);
    HitboxRigidBody.MotionKind = physics::BodyMotionKind::Kinematic;
    HitboxRigidBody.Layer = physics::PhysicsLayer::Hitbox;
    auto& HitboxCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(HitboxEntity);
    HitboxCollider.Shape = physics::ColliderShapeKind::Sphere;
    HitboxCollider.Radius = 0.35f;

    const world::EntityId FallingProp = WorldRef.Spawn("FallingPropThroughHitbox");
    WorldRef.AddOrReplace<world::TransformComponent>(FallingProp).Position = core::WorldPosition64{-8.0, 3.0, 0.0};
    auto& PropRigidBody = WorldRef.AddOrReplace<physics::RigidBodyComponent>(FallingProp);
    PropRigidBody.MotionKind = physics::BodyMotionKind::Dynamic;
    PropRigidBody.Layer = physics::PhysicsLayer::DynamicProp;
    auto& PropCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(FallingProp);
    PropCollider.Shape = physics::ColliderShapeKind::Sphere;
    PropCollider.Radius = 0.25f;

    REQUIRE(Engine.StepFrames(2) == 2ULL);

    physics::RaycastQuery DefaultRay{};
    DefaultRay.Origin = core::WorldPosition64{-8.0, 2.0, 2.0};
    DefaultRay.Direction = core::Vec3{0.0f, 0.0f, -1.0f};
    DefaultRay.MaxDistance = 5.0;
    DefaultRay.LayerMask =
        physics::LayerBit(physics::PhysicsLayer::StaticWorld) | physics::LayerBit(physics::PhysicsLayer::Character);
    CHECK_FALSE(Physics.RaycastClosest(DefaultRay).Hit);

    physics::RaycastQuery HitboxRay = DefaultRay;
    HitboxRay.LayerMask = physics::LayerBit(physics::PhysicsLayer::Hitbox);
    const physics::RaycastHit HitboxResult = Physics.RaycastClosest(HitboxRay);
    CHECK(HitboxResult.Hit);
    CHECK(HitboxResult.Entity == HitboxEntity);

    REQUIRE(Engine.StepFrames(45) == 45ULL);
    // Falling dynamic prop fell right through the y=2.0 Hitbox sphere down toward the floor!
    CHECK(WorldRef.TryGet<world::TransformComponent>(FallingProp)->Position.Y < 1.2);

    // 2. A hard hit (the impulse a car at 15 m/s gives a pedestrian) triggers the 11-limb JPH::Ragdoll -> settles ->
    // GetUp recovery! Deciding that a hit knocks a character down is game logic; the engine only acts on the request.
    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());

    auto* HeroRagdoll = WorldRef.TryGet<physics::RagdollComponent>(Hero);
    REQUIRE(HeroRagdoll != nullptr);
    HeroRagdoll->AutoRecoverWhenSettled = true;
    {
        physics::RagdollTuningParams FastTestProfile = Physics.GetRagdollTuning().GetProfile("default");
        FastTestProfile.MinActiveDurationSec = 0.35f;
        FastTestProfile.SettleRequiredDurationSec = 0.30f;
        FastTestProfile.GetUpDurationSec = 0.45f;
        Physics.GetRagdollTuning().SetProfile("fast_test", FastTestProfile);
        HeroRagdoll->TuningProfile = "fast_test";
    }

    WorldRef.SendRequest(
        physics::TeleportRequest{
            .Target = WorldRef.MakeRef(Hero),
            .Position = core::WorldPosition64{0.0, 0.02, -12.0},
            .Rotation = WorldRef.TryGet<world::TransformComponent>(Hero)->Rotation,
        }
    );
    REQUIRE(Engine.StepFrame());
    WorldRef.SendRequest(
        physics::RagdollActivateRequest{
            .Target = WorldRef.MakeRef(Hero),
            .ImpulseNs = core::Vec3{0.0f, 400.0f, -1000.0f}
        }
    );

    bool TriggeredActiveRagdoll = false;
    for (plana::i32 Tick = 0; Tick < 90; ++Tick) {
        REQUIRE(Engine.StepFrame());
        if (RagdollRunOf(WorldRef, Hero).IsPhysicsActive()) {
            TriggeredActiveRagdoll = true;
            break;
        }
    }
    REQUIRE(TriggeredActiveRagdoll);
    CHECK(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);
    CHECK(CharacterRunOf(WorldRef, Hero).State == physics::CharacterMovementState::Ragdoll);
    CHECK(RagdollRunOf(WorldRef, Hero).CurrentBoundsRadiusM >= 0.45f);

    // Observe settle -> RecoveringFront/RecoveringBack -> Grounded!
    bool SawRecoveryPhase = false;
    bool ReturnedToGrounded = false;
    for (plana::i32 Tick = 0; Tick < 260; ++Tick) {
        REQUIRE(Engine.StepFrame());
        if (RagdollRunOf(WorldRef, Hero).IsRecovering()) {
            SawRecoveryPhase = true;
            const auto AnimationState = WorldRef.TryGet<anim::AnimatorRuntimeComponent>(Hero)->LocomotionState;
            CHECK(
                (AnimationState == anim::LocomotionAnimationState::GetUpFront ||
                 AnimationState == anim::LocomotionAnimationState::GetUpBack)
            );
        }
        if (SawRecoveryPhase && RagdollRunOf(WorldRef, Hero).State == physics::RagdollState::Inactive &&
            CharacterRunOf(WorldRef, Hero).State == physics::CharacterMovementState::Grounded) {
            ReturnedToGrounded = true;
            break;
        }
    }
    CHECK(SawRecoveryPhase);
    CHECK(ReturnedToGrounded);
    CHECK(Physics.FindRagdollLimbPoses(Hero).empty());

    // 3. Verify mid-ragdoll live RagdollTuning patch, Enabled=false recovery, and RemoveComponent
    // Jolt body cleanup (zero leaked ragdoll bodies)!
    HeroRagdoll->TuningProfile = "default";
    WorldRef.SendRequest(
        physics::RagdollActivateRequest{
            .Target = WorldRef.MakeRef(Hero),
            .ImpulseNs = core::Vec3{-120.0f, 90.0f, -180.0f}
        }
    );
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    REQUIRE(RagdollRunOf(WorldRef, Hero).IsPhysicsActive());
    REQUIRE(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);

    std::string TuningError;
    REQUIRE(Physics.GetRagdollTuning()
                .PatchFromJson(nlohmann::json{{"linear_damping", 0.65f}, {"total_mass_kg", 88.0f}}, TuningError));
    REQUIRE(Engine.StepFrame());
    CHECK(RagdollRunOf(WorldRef, Hero).IsPhysicsActive());

    // Disabling RagdollComponent mid-flight must destroy Jolt ragdoll bodies and restore Grounded!
    HeroRagdoll->Enabled = false;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Physics.FindRagdollLimbPoses(Hero).empty());
    CHECK(RagdollRunOf(WorldRef, Hero).State == physics::RagdollState::Inactive);
    CHECK(CharacterRunOf(WorldRef, Hero).State != physics::CharacterMovementState::Ragdoll);

    // Re-enable, trigger again, then Remove<RagdollComponent> while active!
    HeroRagdoll->Enabled = true;
    WorldRef.SendRequest(physics::RagdollActivateRequest{.Target = WorldRef.MakeRef(Hero)});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    REQUIRE(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);
    CHECK(WorldRef.Remove<physics::RagdollComponent>(Hero));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Physics.FindRagdollLimbPoses(Hero).empty());
    CHECK(CharacterRunOf(WorldRef, Hero).State != physics::CharacterMovementState::Ragdoll);

    Engine.Shutdown();
}

TEST_CASE(
    "1000-frame multithreaded headless deterministic Root Motion + Ragdoll + IK "
    "replay (0.0 error)",
    "[physics][ragdoll][determinism]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::vector<platform::InputFrame> Script = BuildDeterministic1000FrameScript();
    REQUIRE(Script.size() == 1000u);

    const auto RunScenario = [&](const char* InstanceName, u32 WorkerThreads, runtime::Runtime& OutEngine) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = InstanceName;
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
        Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
        Config.GameModule = &plana::test::SharedPlayerInputGameModule();
        Config.FixedTimestepSec = 1.0 / 60.0;
        Config.RandomSeed = 0x504C414E415F4D35ULL;
        Config.DeterministicClock = true;
        Config.WorkerThreads = WorkerThreads;

        REQUIRE(OutEngine.Initialize(Config));

        physics::RagdollTuningStore& RagdollStore = OutEngine.GetPhysicsWorld().GetRagdollTuning();
        physics::RagdollTuningParams DeterministicHeroProfile = RagdollStore.GetProfile("default");
        DeterministicHeroProfile.MinActiveDurationSec = 0.45f;
        DeterministicHeroProfile.SettleRequiredDurationSec = 0.35f;
        DeterministicHeroProfile.GetUpDurationSec = 0.55f;
        RagdollStore.SetProfile("det_hero", DeterministicHeroProfile);

        physics::RagdollTuningParams DeterministicBravoProfile = RagdollStore.GetProfile("default");
        DeterministicBravoProfile.MinActiveDurationSec = 0.55f;
        DeterministicBravoProfile.SettleRequiredDurationSec = 0.40f;
        DeterministicBravoProfile.GetUpDurationSec = 0.60f;
        RagdollStore.SetProfile("det_bravo", DeterministicBravoProfile);

        world::World& W = OutEngine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        const world::EntityId Bravo = W.FindEntityByName("Mannequin");
        REQUIRE(Hero.IsValid());
        REQUIRE(Bravo.IsValid());

        for (usize Tick = 0; Tick < Script.size(); ++Tick) {
            if (Tick == 150u) {
                // Trigger Root-Motion CustomState ("Rolling") on VrmHeroine!
                W.SendRequest(anim::AnimationActionRequest{.Target = W.MakeRef(Hero), .StateName = "Rolling"});
                W.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).CurrentTimeSec = 0.0f;
            }
            if (Tick == 220u) {
                // Trigger simultaneous Jolt Ragdolls with asymmetric impulses on Hero & Bravo!
                auto* HeroRagdoll = W.TryGet<physics::RagdollComponent>(Hero);
                HeroRagdoll->TuningProfile = "det_hero";
                W.SendRequest(
                    physics::RagdollActivateRequest{
                        .Target = W.MakeRef(Hero),
                        .ImpulseNs = core::Vec3{-165.0f, 85.0f, -290.0f}
                    }
                );

                auto* BravoRagdoll = W.TryGet<physics::RagdollComponent>(Bravo);
                BravoRagdoll->TuningProfile = "det_bravo";
                W.SendRequest(
                    physics::RagdollActivateRequest{
                        .Target = W.MakeRef(Bravo),
                        .ImpulseNs = core::Vec3{140.0f, 70.0f, 240.0f}
                    }
                );
            }

            OutEngine.GetPlatform().InjectInput(Script[Tick]);
            REQUIRE(OutEngine.StepFrame());
        }
    };

    runtime::Runtime EngineA;
    runtime::Runtime EngineB;
    RunScenario("plana-det-1T", 1u, EngineA);
    RunScenario("plana-det-4T", 4u, EngineB);

    const world::World& WorldA = EngineA.GetWorld();
    const world::World& WorldB = EngineB.GetWorld();
    const std::vector<world::EntityId> EntitiesA = WorldA.GetAliveEntitiesSorted();
    const std::vector<world::EntityId> EntitiesB = WorldB.GetAliveEntitiesSorted();
    REQUIRE(EntitiesA.size() == EntitiesB.size());

    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    REQUIRE(HeroA.IsValid());
    // HeroAlpha rolled, tumbled in Jolt Ragdoll, stood back up, and sprinted on foot!
    CHECK(RagdollRunOf(WorldA, HeroA).State == physics::RagdollState::Inactive);
    CHECK(
        WorldA.TryGet<world::TransformComponent>(HeroA)->Position.DistanceSquaredTo(
            core::WorldPosition64{0.0, 0.0, 0.0}
        ) > 25.0
    );

    f64 MaxPositionError = 0.0;
    f32 MaxRotationError = 0.0f;
    f32 MaxSkinError = 0.0f;

    for (usize Index = 0; Index < EntitiesA.size(); ++Index) {
        const world::EntityId EntityA = EntitiesA[Index];
        const world::EntityId EntityB = EntitiesB[Index];
        REQUIRE(EntityA == EntityB);

        const auto* TransformA = WorldA.TryGet<world::TransformComponent>(EntityA);
        const auto* TransformB = WorldB.TryGet<world::TransformComponent>(EntityB);
        if (TransformA != nullptr && TransformB != nullptr) {
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.X - TransformB->Position.X));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Y - TransformB->Position.Y));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Z - TransformB->Position.Z));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.w - TransformB->Rotation.w));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.x - TransformB->Rotation.x));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.y - TransformB->Rotation.y));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.z - TransformB->Rotation.z));
        }

        const auto* RagdollA = WorldA.TryGet<physics::RagdollRuntimeComponent>(EntityA);
        const auto* RagdollB = WorldB.TryGet<physics::RagdollRuntimeComponent>(EntityB);
        if (RagdollA != nullptr && RagdollB != nullptr) {
            CHECK(RagdollA->State == RagdollB->State);
            CHECK(RagdollA->ActiveTimerSec == RagdollB->ActiveTimerSec);
            CHECK(RagdollA->SettledTimerSec == RagdollB->SettledTimerSec);
        }

        const auto* RunA = WorldA.TryGet<anim::AnimatorRuntimeComponent>(EntityA);
        const auto* RunB = WorldB.TryGet<anim::AnimatorRuntimeComponent>(EntityB);
        if (RunA != nullptr && RunB != nullptr) {
            CHECK(RunA->TargetState == RunB->TargetState);
            CHECK(RunA->NormalizedPhase == RunB->NormalizedPhase);
        }

        const auto* FootA = WorldA.TryGet<anim::FootPlacementRuntimeComponent>(EntityA);
        const auto* FootB = WorldB.TryGet<anim::FootPlacementRuntimeComponent>(EntityB);
        if (FootA != nullptr && FootB != nullptr) {
            CHECK(FootA->PelvisHeightOffsetM == FootB->PelvisHeightOffsetM);
        }

        const auto SkinA = plana::anim::FindSkinningPalette(EngineA.GetWorld(), EntityA);
        const auto SkinB = plana::anim::FindSkinningPalette(EngineB.GetWorld(), EntityB);
        REQUIRE(SkinA.size() == SkinB.size());
        for (usize JIndex = 0; JIndex < SkinA.size(); ++JIndex) {
            for (plana::i32 Column = 0; Column < 4; ++Column) {
                for (plana::i32 Row = 0; Row < 4; ++Row) {
                    MaxSkinError =
                        std::max(MaxSkinError, std::abs(SkinA[JIndex][Column][Row] - SkinB[JIndex][Column][Row]));
                }
            }
        }
    }

    CHECK(MaxPositionError == 0.0);
    CHECK(MaxRotationError == 0.0f);
    CHECK(MaxSkinError == 0.0f);

    EngineA.Shutdown();
    EngineB.Shutdown();
}
