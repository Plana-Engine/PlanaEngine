#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Log.h"
#include "plana/games/vehicle_sandbox/VehicleGameplayComponents.h"
#include "plana/games/vehicle_sandbox/VehicleSandboxModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] std::vector<plana::platform::InputFrame> BuildM5Deterministic1000FrameScript() {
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
                Frame.SetButtonDown(platform::InputButton::Jump, true);
            }
        } else if (Index >= 620u && Index < 910u) {
            // Post-ragdoll-recovery sprint & curve!
            Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
            Frame.SetButtonDown(platform::InputButton::Sprint, true);
        } else if (Index >= 910u) {
            Frame.SetButtonDown(platform::InputButton::Crouch, true);
        }
    }
    return Script;
}

}  // namespace

TEST_CASE("M5 Foot Placement IK, Slope Ankle Normal, Look-At Cone Clamp, & Steering Hand IK", "[physics][ik][m5]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::vehicle_sandbox::VehicleSandboxModule VehicleModule;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m5-ik";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &VehicleModule;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(20) == 20ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Bravo = WorldRef.FindEntityByName("Mannequin");
    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId Coupe = WorldRef.FindEntityByName("TestCoupe");
    REQUIRE(Bravo.IsValid());
    REQUIRE(Hero.IsValid());
    REQUIRE(Coupe.IsValid());

    // 1. Asymmetric stair step Foot Placement IK + Pelvis height drop on the mannequin!
    const auto* BravoFoot = WorldRef.TryGet<anim::FootPlacementComponent>(Bravo);
    REQUIRE(BravoFoot != nullptr);
    CHECK(BravoFoot->Active);
    CHECK(BravoFoot->Weight > 0.70f);
    CHECK(BravoFoot->PelvisHeightOffsetM < -0.10f);
    CHECK(BravoFoot->LeftFootTargetModel.y > BravoFoot->RightFootTargetModel.y + 0.12f);

    // 2. Move the mannequin onto the 14-degree IkSlopeRamp -> verify slope normal alignment!
    WorldRef.TryGet<world::TransformComponent>(Bravo)->Position = core::WorldPosition64{-3.2, 0.38, -1.0};
    REQUIRE(Engine.StepFrames(12) == 12ULL);
    CHECK(std::abs(BravoFoot->LeftFootNormalModel.z) > 0.12f);
    CHECK(BravoFoot->LeftFootNormalModel.y < 0.99f);

    // 3. Look-At IK: left vs right target yaw & behind-head cone clamp!
    auto* HeroLookAt = WorldRef.TryGet<anim::LookAtIkComponent>(Hero);
    auto* HeroHand = WorldRef.TryGet<anim::HandIkComponent>(Hero);
    REQUIRE(HeroLookAt != nullptr);
    REQUIRE(HeroHand != nullptr);
    WorldRef.TryGet<anim::AnimatorComponent>(Hero)->UpperBodyWeight = 0.0f;

    const asset::HumanoidAvatarData* HeroAvatar = Engine.GetAnimation().FindEntityAvatar(Hero);
    REQUIRE(HeroAvatar != nullptr);
    const i32 HeadIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::Head);
    REQUIRE(HeadIndex >= 0);
    const core::Quat InverseHeadTPose =
        glm::inverse(HeroAvatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].TPoseModelRotation);
    const auto EvaluateHeadGazeDirection = [&]() -> core::Vec3 {
        const core::Mat4& HeadMatrix =
            Engine.GetAnimation().FindModelSpaceMatrices(Hero)[static_cast<usize>(HeadIndex)];
        const core::Quat HeadRotation = glm::normalize(glm::quat_cast(core::Mat3{HeadMatrix}));
        return glm::normalize((HeadRotation * InverseHeadTPose) * core::Vec3{0.0f, 0.0f, 1.0f});
    };

    HeroLookAt->Enabled = true;
    HeroLookAt->Weight = 1.0f;
    HeroLookAt->TargetWorld = core::WorldPosition64{2.5, 1.50, 2.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec3 HeadForwardLeft = EvaluateHeadGazeDirection();

    HeroLookAt->TargetWorld = core::WorldPosition64{-3.5, 1.50, 2.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec3 HeadForwardRight = EvaluateHeadGazeDirection();
    CHECK(HeadForwardLeft.x > 0.15f);
    CHECK(HeadForwardRight.x < -0.15f);

    // Target directly behind character (-Z) must clamp cleanly without twisting head 180 degrees!
    HeroLookAt->TargetWorld = core::WorldPosition64{-0.4, 1.50, -5.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec3 HeadForwardClamped = EvaluateHeadGazeDirection();
    CHECK(HeadForwardClamped.z > -0.35f);

    // Pre-rotated animated head pose in SolveLookAtIk must converge accurately onto target yaw
    // without overshooting, and NaN target inputs must be rejected cleanly!
    {
        asset::SkeletonAssetData LookSkeleton{};
        LookSkeleton.Joints.push_back(
            asset::SkeletonJointDescription{
                .Name = "Head",
                .ParentIndex = -1,
                .BindTranslation = core::Vec3{0.0f, 1.5f, 0.0f},
            }
        );
        std::vector<anim::JointLocalTransform> Poses = {
            anim::JointLocalTransform{
                .Translation = core::Vec3{0.0f, 1.5f, 0.0f},
                // Pre-rotated +25 deg yaw by animation clip before IK!
                .Rotation = glm::angleAxis(glm::radians(25.0f), core::Vec3{0.0f, 1.0f, 0.0f}),
            },
        };
        std::vector<core::Mat4> ModelMatrices;
        std::vector<core::Mat4> SkinMatrices;
        anim::ComputeModelAndSkinningMatrices(LookSkeleton, Poses, ModelMatrices, SkinMatrices);

        // Aim at +25 deg yaw: head is ALREADY aiming at +25 deg, so SolveLookAtIk must hold +25 deg
        // instead of compounding to +50 deg!
        const f32 DesiredYaw = glm::radians(25.0f);
        const bool Solved = anim::SolveLookAtIk(
            LookSkeleton,
            Poses,
            ModelMatrices,
            SkinMatrices,
            anim::LookAtIkTarget{
                .Enabled = true,
                .HeadJointIndex = 0,
                .TargetModelPosition = core::Vec3{2.0f * std::sin(DesiredYaw), 1.5f, 2.0f * std::cos(DesiredYaw)},
                .Weight = 1.0f,
            }
        );
        CHECK(Solved);
        const core::Vec3 AimForward = Poses[0].Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
        CHECK(std::atan2(AimForward.x, AimForward.z) == Catch::Approx(DesiredYaw).margin(1e-3f));

        // NaN target position must return false without corrupting Poses!
        const bool SolvedNan = anim::SolveLookAtIk(
            LookSkeleton,
            Poses,
            ModelMatrices,
            SkinMatrices,
            anim::LookAtIkTarget{
                .Enabled = true,
                .HeadJointIndex = 0,
                .TargetModelPosition = core::Vec3{std::numeric_limits<f32>::quiet_NaN(), 1.5f, 2.0f},
                .Weight = 1.0f,
            }
        );
        CHECK_FALSE(SolvedNan);
        CHECK(std::isfinite(Poses[0].Rotation.w));
    }

    // 4. Enter TestCoupe -> verify Foot IK disables and Steering Wheel Hand IK rotates with steer!
    WorldRef.TryGet<world::TransformComponent>(Coupe)->Position = core::WorldPosition64{0.0, 0.66, 4.0};
    WorldRef.TryGet<world::TransformComponent>(Coupe)->Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    WorldRef.TryGet<world::TransformComponent>(Hero)->Position = core::WorldPosition64{-1.95, 0.02, 4.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    {
        platform::InputFrame EnterInput{};
        EnterInput.SetButtonDown(platform::InputButton::Interact, true);
        Engine.GetPlatform().InjectInput(EnterInput);
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(Engine.StepFrames(26) == 26ULL);
    REQUIRE(
        WorldRef.TryGet<games::vehicle_sandbox::VehicleOccupantComponent>(Hero)->State ==
        games::vehicle_sandbox::VehicleOccupantState::Driving
    );
    CHECK(HeroHand->Weight > 0.85f);
    CHECK(WorldRef.TryGet<anim::FootPlacementComponent>(Hero)->Weight < 0.15f);

    for (int Tick = 0; Tick < 12; ++Tick) {
        platform::InputFrame SteerLeft{};
        SteerLeft.MoveAxis.x = -1.0f;
        Engine.GetPlatform().InjectInput(SteerLeft);
        REQUIRE(Engine.StepFrame());
    }
    const f32 LeftHandYSteerNegative = HeroHand->LeftTargetModel.y;
    const f32 RightHandYSteerNegative = HeroHand->RightTargetModel.y;

    for (int Tick = 0; Tick < 20; ++Tick) {
        platform::InputFrame SteerRight{};
        SteerRight.MoveAxis.x = 1.0f;
        Engine.GetPlatform().InjectInput(SteerRight);
        REQUIRE(Engine.StepFrame());
    }
    const f32 LeftHandYSteerPosition = HeroHand->LeftTargetModel.y;
    const f32 RightHandYSteerPosition = HeroHand->RightTargetModel.y;

    CHECK(std::abs(LeftHandYSteerPosition - LeftHandYSteerNegative) > 0.05f);
    CHECK(
        (LeftHandYSteerPosition - LeftHandYSteerNegative) * (RightHandYSteerPosition - RightHandYSteerNegative) < 0.0f
    );

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "M5 Ragdoll anatomical T-pose elbow hinge limits & rig-independent prone/supine GetUp on MPFB2 and VRM",
    "[physics][ragdoll][m5]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m5-ragdoll-axes";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(8) == 8ULL);

    world::World& W = Engine.GetWorld();
    physics::PhysicsWorld& Physics = Engine.GetPhysics();

    // Remove props/cars around origin so prone/supine ragdoll falls hit clean flat ground.
    if (const world::EntityId Coupe = W.FindEntityByName("TestCoupe"); Coupe.IsValid()) {
        REQUIRE(W.DestroyEntity(Coupe));
    }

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
        const asset::HumanoidAvatarData* Avatar = Engine.GetAnimation().FindEntityAvatar(Entity);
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
        auto* Transform = W.TryGet<world::TransformComponent>(Entity);
        REQUIRE(Ragdoll != nullptr);
        REQUIRE(Transform != nullptr);
        Ragdoll->TuningProfile = "quick_recover";
        Ragdoll->AutoRecoverWhenSettled = true;

        // Case A: Forward push (+Z) from upright facing +Z -> must land prone (RecoveringFront)
        // with upright yaw still facing +Z, and elbow bend/twist strictly bounded throughout!
        Transform->Position = core::WorldPosition64{BaseX, 0.05, 8.0};
        Transform->Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        if (auto* Character = W.TryGet<physics::CharacterControllerComponent>(Entity)) {
            Character->State = physics::CharacterMovementState::Grounded;
            Character->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
        }
        REQUIRE(Engine.StepFrames(4) == 4ULL);

        Ragdoll->TriggerRequested = true;
        Ragdoll->PendingImpulseNs = core::Vec3{0.0f, 20.0f, 260.0f};

        f32 MaxLeftBendRad = 0.0f;
        f32 MinLeftBendRad = 0.0f;
        f32 MaxOutOfPlaneDeflection = 0.0f;
        f32 MaxForearmTwistSin = 0.0f;
        physics::RagdollState ObservedRecoveryA = physics::RagdollState::Inactive;

        for (int Tick = 0; Tick < 240; ++Tick) {
            REQUIRE(Engine.StepFrame());
            const auto Poses = Physics.FindRagdollLimbPoses(Entity);
            if (Poses.size() == physics::RagdollLimbCount) {
                const core::Quat LUpperCanonical = glm::normalize(Poses[3].WorldRotation * InverseLUpperT);
                const core::Quat LLowerCanonical = glm::normalize(Poses[4].WorldRotation * InverseLLowerT);
                const core::Quat RelativeL = glm::normalize(glm::inverse(LUpperCanonical) * LLowerCanonical);

                // In canonical T-pose, left forearm axis is +X and flexion rotates +X -> +Z around -Y.
                const core::Vec3 ForearmDirection = RelativeL * core::Vec3{1.0f, 0.0f, 0.0f};
                const f32 BendRad = std::atan2(ForearmDirection.z, ForearmDirection.x);
                MaxLeftBendRad = std::max(MaxLeftBendRad, BendRad);
                MinLeftBendRad = std::min(MinLeftBendRad, BendRad);
                MaxOutOfPlaneDeflection = std::max(MaxOutOfPlaneDeflection, std::abs(ForearmDirection.y));

                // Undo pure flexion around -Y and measure residual forearm axial twist around +X.
                const core::Quat PureFlex = glm::angleAxis(BendRad, core::Vec3{0.0f, -1.0f, 0.0f});
                const core::Quat ResidualTwist = glm::normalize(glm::inverse(PureFlex) * RelativeL);
                const core::Vec3 TwistedUp = ResidualTwist * core::Vec3{0.0f, 1.0f, 0.0f};
                MaxForearmTwistSin = std::max(MaxForearmTwistSin, std::abs(TwistedUp.z));

                const core::Quat RUpperCanonical = glm::normalize(Poses[5].WorldRotation * InverseRUpperT);
                const core::Quat RLowerCanonical = glm::normalize(Poses[6].WorldRotation * InverseRLowerT);
                const core::Quat RelativeR = glm::normalize(glm::inverse(RUpperCanonical) * RLowerCanonical);
                const core::Vec3 RForearmDirection = RelativeR * core::Vec3{-1.0f, 0.0f, 0.0f};
                const f32 RBendRad = std::atan2(RForearmDirection.z, -RForearmDirection.x);
                CHECK(RBendRad >= core::ToRadians(QuickRecover.HingeMinAngleDeg - core::Degrees{8.0f}).Value);
                CHECK(RBendRad <= MaxElbowRad + glm::radians(8.0f));
            }
            if (Ragdoll->IsRecovering() && ObservedRecoveryA == physics::RagdollState::Inactive) {
                ObservedRecoveryA = Ragdoll->State;
                const core::Vec3 StandForward = Transform->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                CHECK(StandForward.z > 0.70f);
            }
            if (ObservedRecoveryA != physics::RagdollState::Inactive &&
                Ragdoll->State == physics::RagdollState::Inactive) {
                break;
            }
        }

        CHECK(MinLeftBendRad >= core::ToRadians(QuickRecover.HingeMinAngleDeg - core::Degrees{8.0f}).Value);
        CHECK(MaxLeftBendRad <= MaxElbowRad + glm::radians(8.0f));
        CHECK(MaxOutOfPlaneDeflection < 0.18f);
        CHECK(MaxForearmTwistSin < 0.20f);
        CHECK(ObservedRecoveryA == physics::RagdollState::RecoveringFront);

        // Wait until fully back to Inactive/Grounded, then test Case B: Backward push (-Z) ->
        // must land supine (RecoveringBack) while STILL facing +Z!
        REQUIRE(Engine.StepFrames(30) == 30ULL);
        Transform->Position = core::WorldPosition64{BaseX, 0.05, 8.0};
        Transform->Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        if (auto* Character = W.TryGet<physics::CharacterControllerComponent>(Entity)) {
            Character->State = physics::CharacterMovementState::Grounded;
            Character->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
        }
        REQUIRE(Engine.StepFrames(4) == 4ULL);

        Ragdoll->TriggerRequested = true;
        Ragdoll->PendingImpulseNs = core::Vec3{0.0f, 20.0f, -260.0f};

        physics::RagdollState ObservedRecoveryB = physics::RagdollState::Inactive;
        for (int Tick = 0; Tick < 240; ++Tick) {
            REQUIRE(Engine.StepFrame());
            if (Ragdoll->IsRecovering() && ObservedRecoveryB == physics::RagdollState::Inactive) {
                ObservedRecoveryB = Ragdoll->State;
                const core::Vec3 StandForward = Transform->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                CHECK(StandForward.z > 0.70f);
            }
            if (ObservedRecoveryB != physics::RagdollState::Inactive &&
                Ragdoll->State == physics::RagdollState::Inactive) {
                break;
            }
        }
        CHECK(ObservedRecoveryB == physics::RagdollState::RecoveringBack);
    };

    VerifyElbowLimitsAndProneSupine(Hero, -4.0);
    VerifyElbowLimitsAndProneSupine(Bravo, 4.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "M5 Hitbox query layer, vehicle-impact Jolt Ragdoll trigger, & settled Get-Up recovery",
    "[physics][ragdoll][m5]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::vehicle_sandbox::VehicleSandboxModule VehicleModule;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m5-ragdoll";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &VehicleModule;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(6) == 6ULL);

    world::World& WorldRef = Engine.GetWorld();
    physics::PhysicsWorld& Physics = Engine.GetPhysics();

    // 1. Verify PhysicsLayer::Hitbox responds to explicit Hitbox raycasts while never blocking
    // rigid-body simulation or StaticWorld/Character queries!
    const world::EntityId HitboxEntity = WorldRef.CreateEntity("HeadHitbox");
    WorldRef.AddOrReplace<world::TransformComponent>(HitboxEntity).Position = core::WorldPosition64{8.0, 2.0, 0.0};
    auto& HitboxRigidBody = WorldRef.AddOrReplace<physics::RigidBodyComponent>(HitboxEntity);
    HitboxRigidBody.MotionKind = physics::BodyMotionKind::Kinematic;
    HitboxRigidBody.Layer = physics::PhysicsLayer::Hitbox;
    auto& HitboxCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(HitboxEntity);
    HitboxCollider.Shape = physics::ColliderShapeKind::Sphere;
    HitboxCollider.Radius = 0.35f;

    const world::EntityId FallingProp = WorldRef.CreateEntity("FallingPropThroughHitbox");
    WorldRef.AddOrReplace<world::TransformComponent>(FallingProp).Position = core::WorldPosition64{8.0, 3.0, 0.0};
    auto& PropRigidBody = WorldRef.AddOrReplace<physics::RigidBodyComponent>(FallingProp);
    PropRigidBody.MotionKind = physics::BodyMotionKind::Dynamic;
    PropRigidBody.Layer = physics::PhysicsLayer::DynamicProp;
    auto& PropCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(FallingProp);
    PropCollider.Shape = physics::ColliderShapeKind::Sphere;
    PropCollider.Radius = 0.25f;

    REQUIRE(Engine.StepFrames(2) == 2ULL);

    physics::RaycastQuery DefaultRay{};
    DefaultRay.Origin = core::WorldPosition64{8.0, 2.0, -2.0};
    DefaultRay.Direction = core::Vec3{0.0f, 0.0f, 1.0f};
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

    // 2. High-speed vehicle impact triggers 11-limb JPH::Ragdoll -> settles -> GetUp recovery!
    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId Coupe = WorldRef.FindEntityByName("TestCoupe");
    REQUIRE(Hero.IsValid());
    REQUIRE(Coupe.IsValid());

    auto* HeroRagdoll = WorldRef.TryGet<physics::RagdollComponent>(Hero);
    REQUIRE(HeroRagdoll != nullptr);
    // VehicleSandboxModule adds PedestrianImpact to every ragdoll entity on scene load.
    REQUIRE(WorldRef.TryGet<games::vehicle_sandbox::PedestrianImpactComponent>(Hero) != nullptr);
    HeroRagdoll->AutoRecoverWhenSettled = true;
    {
        games::vehicle_sandbox::PedestrianImpactTuningParams FastImpact =
            VehicleModule.GetImpactTuning().GetProfile("default");
        FastImpact.ImpactSpeedThresholdMps = 6.0f;
        VehicleModule.GetImpactTuning().SetProfile("fast_test", FastImpact);

        physics::RagdollTuningParams FastTestProfile = Physics.GetRagdollTuning().GetProfile("default");
        FastTestProfile.MinActiveDurationSec = 0.35f;
        FastTestProfile.SettleRequiredDurationSec = 0.30f;
        FastTestProfile.GetUpDurationSec = 0.45f;
        Physics.GetRagdollTuning().SetProfile("fast_test", FastTestProfile);
        HeroRagdoll->TuningProfile = "fast_test";
    }

    // Position Hero at [0, 0.02, 12.0] and launch unmanned TestCoupe from [0, 0.66, 2.5] at 15 m/s!
    WorldRef.TryGet<world::TransformComponent>(Hero)->Position = core::WorldPosition64{0.0, 0.02, 12.0};
    WorldRef.TryGet<world::TransformComponent>(Coupe)->Position = core::WorldPosition64{0.0, 0.66, 2.5};
    WorldRef.TryGet<world::TransformComponent>(Coupe)->Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    auto* CoupeVehicle = WorldRef.TryGet<physics::VehicleComponent>(Coupe);
    REQUIRE(CoupeVehicle != nullptr);
    CoupeVehicle->ParkingBrakeEngaged = false;
    CoupeVehicle->ThrottleInput = 1.0f;
    REQUIRE(Engine.StepFrame());
    Physics.AddImpulse(Coupe, core::Vec3{0.0f, 0.0f, 1420.0f * 15.0f});

    bool TriggeredActiveRagdoll = false;
    for (int Tick = 0; Tick < 90; ++Tick) {
        REQUIRE(Engine.StepFrame());
        if (HeroRagdoll->IsPhysicsActive()) {
            TriggeredActiveRagdoll = true;
            break;
        }
    }
    REQUIRE(TriggeredActiveRagdoll);
    CHECK(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);
    CHECK(
        WorldRef.TryGet<physics::CharacterControllerComponent>(Hero)->State == physics::CharacterMovementState::Ragdoll
    );
    CHECK(HeroRagdoll->CurrentBoundsRadiusM >= 0.45f);

    // Move Coupe clear so it doesn't keep nudging the fallen pedestrian, then observe settle ->
    // RecoveringFront/RecoveringBack -> Grounded!
    REQUIRE(WorldRef.DestroyEntity(Coupe));

    bool SawRecoveryPhase = false;
    bool ReturnedToGrounded = false;
    for (int Tick = 0; Tick < 260; ++Tick) {
        REQUIRE(Engine.StepFrame());
        if (HeroRagdoll->IsRecovering()) {
            SawRecoveryPhase = true;
            const auto AnimationState = WorldRef.TryGet<anim::AnimatorComponent>(Hero)->LocomotionState;
            CHECK(
                (AnimationState == anim::LocomotionAnimationState::GetUpFront ||
                 AnimationState == anim::LocomotionAnimationState::GetUpBack)
            );
        }
        if (SawRecoveryPhase && HeroRagdoll->State == physics::RagdollState::Inactive &&
            WorldRef.TryGet<physics::CharacterControllerComponent>(Hero)->State ==
                physics::CharacterMovementState::Grounded) {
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
    HeroRagdoll->TriggerRequested = true;
    HeroRagdoll->PendingImpulseNs = core::Vec3{120.0f, 90.0f, 180.0f};
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    REQUIRE(HeroRagdoll->IsPhysicsActive());
    REQUIRE(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);

    std::string TuningError;
    REQUIRE(Physics.GetRagdollTuning()
                .PatchFromJson(nlohmann::json{{"linear_damping", 0.65f}, {"total_mass_kg", 88.0f}}, TuningError));
    REQUIRE(Engine.StepFrame());
    CHECK(HeroRagdoll->IsPhysicsActive());

    // Disabling RagdollComponent mid-flight must destroy Jolt ragdoll bodies and restore Grounded!
    HeroRagdoll->Enabled = false;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Physics.FindRagdollLimbPoses(Hero).empty());
    CHECK(HeroRagdoll->State == physics::RagdollState::Inactive);
    CHECK(
        WorldRef.TryGet<physics::CharacterControllerComponent>(Hero)->State != physics::CharacterMovementState::Ragdoll
    );

    // Re-enable, trigger again, then Remove<RagdollComponent> while active!
    HeroRagdoll->Enabled = true;
    HeroRagdoll->TriggerRequested = true;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    REQUIRE(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);
    CHECK(WorldRef.Remove<physics::RagdollComponent>(Hero));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Physics.FindRagdollLimbPoses(Hero).empty());
    CHECK(
        WorldRef.TryGet<physics::CharacterControllerComponent>(Hero)->State != physics::CharacterMovementState::Ragdoll
    );

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "M5 Exit Gate: 1000-frame multithreaded headless deterministic Root Motion + Ragdoll + IK "
    "replay (0.0 error)",
    "[physics][ragdoll][determinism][m5]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const std::vector<platform::InputFrame> Script = BuildM5Deterministic1000FrameScript();
    REQUIRE(Script.size() == 1000u);

    const auto RunScenario = [&](const char* InstanceName, u32 WorkerThreads, runtime::Runtime& OutEngine) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = InstanceName;
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        Config.DemoScene = render::DemoSceneKind::WorldScene;
        Config.ContentRootDirectory = GetContentDirectory().string();
        Config.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
        Config.FixedTimestepSec = 1.0 / 60.0;
        Config.RandomSeed = 0x504C414E415F4D35ULL;
        Config.DeterministicClock = true;
        Config.WorkerThreads = WorkerThreads;

        REQUIRE(OutEngine.Initialize(Config));

        physics::RagdollTuningStore& RagdollStore = OutEngine.GetPhysics().GetRagdollTuning();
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
                auto* HeroAnimation = W.TryGet<anim::AnimatorComponent>(Hero);
                HeroAnimation->LocomotionState = anim::LocomotionAnimationState::CustomState;
                HeroAnimation->CustomStateName = "Rolling";
                HeroAnimation->CurrentTimeSec = 0.0f;
            }
            if (Tick == 220u) {
                // Trigger simultaneous Jolt Ragdolls with asymmetric impulses on Hero & Bravo!
                auto* HeroRagdoll = W.TryGet<physics::RagdollComponent>(Hero);
                HeroRagdoll->TuningProfile = "det_hero";
                HeroRagdoll->TriggerRequested = true;
                HeroRagdoll->PendingImpulseNs = core::Vec3{165.0f, 85.0f, 290.0f};

                auto* BravoRagdoll = W.TryGet<physics::RagdollComponent>(Bravo);
                BravoRagdoll->TuningProfile = "det_bravo";
                BravoRagdoll->TriggerRequested = true;
                BravoRagdoll->PendingImpulseNs = core::Vec3{-140.0f, 70.0f, -240.0f};
            }

            OutEngine.GetPlatform().InjectInput(Script[Tick]);
            REQUIRE(OutEngine.StepFrame());
        }
    };

    runtime::Runtime EngineA;
    runtime::Runtime EngineB;
    RunScenario("plana-m5-det-1T", 1u, EngineA);
    RunScenario("plana-m5-det-4T", 4u, EngineB);

    const world::World& WorldA = EngineA.GetWorld();
    const world::World& WorldB = EngineB.GetWorld();
    const std::vector<world::EntityId> EntitiesA = WorldA.GetAliveEntitiesSorted();
    const std::vector<world::EntityId> EntitiesB = WorldB.GetAliveEntitiesSorted();
    REQUIRE(EntitiesA.size() == EntitiesB.size());

    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    REQUIRE(HeroA.IsValid());
    // HeroAlpha rolled, tumbled in Jolt Ragdoll, stood back up, and sprinted on foot!
    CHECK(WorldA.TryGet<physics::RagdollComponent>(HeroA)->State == physics::RagdollState::Inactive);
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

        const auto* RagdollA = WorldA.TryGet<physics::RagdollComponent>(EntityA);
        const auto* RagdollB = WorldB.TryGet<physics::RagdollComponent>(EntityB);
        if (RagdollA != nullptr && RagdollB != nullptr) {
            CHECK(RagdollA->State == RagdollB->State);
            CHECK(RagdollA->ActiveTimerSec == RagdollB->ActiveTimerSec);
            CHECK(RagdollA->SettledTimerSec == RagdollB->SettledTimerSec);
        }

        const auto* AnimationA = WorldA.TryGet<anim::AnimatorComponent>(EntityA);
        const auto* AnimationB = WorldB.TryGet<anim::AnimatorComponent>(EntityB);
        if (AnimationA != nullptr && AnimationB != nullptr) {
            CHECK(AnimationA->LocomotionState == AnimationB->LocomotionState);
            CHECK(AnimationA->NormalizedPhase == AnimationB->NormalizedPhase);
        }

        const auto* FootA = WorldA.TryGet<anim::FootPlacementComponent>(EntityA);
        const auto* FootB = WorldB.TryGet<anim::FootPlacementComponent>(EntityB);
        if (FootA != nullptr && FootB != nullptr) {
            CHECK(FootA->PelvisHeightOffsetM == FootB->PelvisHeightOffsetM);
        }

        const auto SkinA = EngineA.GetAnimation().FindSkinningPalette(EntityA);
        const auto SkinB = EngineB.GetAnimation().FindSkinningPalette(EntityB);
        REQUIRE(SkinA.size() == SkinB.size());
        for (usize JIndex = 0; JIndex < SkinA.size(); ++JIndex) {
            for (int Column = 0; Column < 4; ++Column) {
                for (int Row = 0; Row < 4; ++Row) {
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
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
