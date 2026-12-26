#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "PhysicsWriteKey.h"
#include "PlayerInputGameModule.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestPhysicsSync.h"
#include "TestRecordedLog.h"
#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Json.h"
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
            Frame.InjectedMove = core::Vec2{0.75f, 0.85f};
            Frame.LookDelta = core::Vec2{0.25f, 0.0f};
        } else if (Index >= 120u && Index < 210u) {
            Frame.InjectedMove = core::Vec2{-0.65f, -0.80f};
            if (Index == 140u) {
                Frame.SetKeyDown(platform::KeyCode::Space, true);
            }
        } else if (Index >= 620u && Index < 910u) {
            Frame.InjectedMove = core::Vec2{0.35f, 1.0f};
            Frame.SetKeyDown(platform::KeyCode::LeftShift, true);
        } else if (Index >= 910u) {
            Frame.SetKeyDown(platform::KeyCode::LeftControl, true);
        }
    }
    return Script;
}

}  // namespace

TEST_CASE("A ragdoll widens the drawn mesh's culling bounds only while it moves the limbs", "[physics][ragdoll]") {
    using plana::physics::RagdollState;
    plana::physics::RagdollRuntimeComponent Ragdoll{.CurrentBoundsRadiusM = 1.4f};

    CHECK(Ragdoll.GetDrawBoundsRadiusM() == 0.0f);
    Ragdoll.State = RagdollState::ActivePhysics;
    CHECK(Ragdoll.GetDrawBoundsRadiusM() == 1.4f);
    Ragdoll.State = RagdollState::GettingUpFaceUp;
    CHECK(Ragdoll.GetDrawBoundsRadiusM() == plana::physics::RagdollRecoveringBoundsRadiusM);
    Ragdoll.State = RagdollState::GettingUpFaceDown;
    Ragdoll.CurrentBoundsRadiusM = 2.5f;
    CHECK(Ragdoll.GetDrawBoundsRadiusM() == 2.5f);
}

TEST_CASE(
    "Ragdoll anatomical T-pose elbow hinge limits & rig-independent prone/supine GetUp on MPFB2 and VRM",
    "[physics][ragdoll]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-ragdoll-axes";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
    REQUIRE(Engine.StepFrames(8) == 8ULL);

    world::World& W = Engine.GetWorld();
    physics::PhysicsWorld& Physics = Engine.GetPhysicsWorld();

    const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
    const world::EntityId Bravo = W.FindEntityByName("Mannequin");
    REQUIRE(Hero.IsValid());
    REQUIRE(Bravo.IsValid());

    const physics::RagdollComponent DefaultBody{};
    const auto VerifyElbowLimitsAndProneSupine = [&](world::EntityId Entity, f64 BaseX) {
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Entity);
        REQUIRE(Avatar != nullptr);
        const f32 MaxElbowRad = core::ToRadians(DefaultBody.ElbowMaxBendDeg).Value;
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
        Ragdoll->MinActiveDurationSec = 0.30f;
        Ragdoll->SettleRequiredDurationSec = 0.25f;
        Ragdoll->GetUpDurationSec = 0.35f;
        Ragdoll->AutoRecoverWhenSettled = true;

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

                const core::Vec3 ForearmDirection = RelativeL * core::Vec3{-1.0f, 0.0f, 0.0f};
                const f32 BendRad = std::atan2(-ForearmDirection.z, -ForearmDirection.x);
                MaxLeftBendRad = std::max(MaxLeftBendRad, BendRad);
                MinLeftBendRad = std::min(MinLeftBendRad, BendRad);
                MaxOutOfPlaneDeflection = std::max(MaxOutOfPlaneDeflection, std::abs(ForearmDirection.y));

                const core::Quat PureFlex = glm::angleAxis(BendRad, core::Vec3{0.0f, -1.0f, 0.0f});
                const core::Quat ResidualTwist = glm::normalize(glm::inverse(PureFlex) * RelativeL);
                const core::Vec3 TwistedUp = ResidualTwist * core::Vec3{0.0f, 1.0f, 0.0f};
                MaxForearmTwistSin = std::max(MaxForearmTwistSin, std::abs(TwistedUp.z));

                const core::Quat RUpperCanonical = glm::normalize(Poses[5].WorldRotation * InverseRUpperT);
                const core::Quat RLowerCanonical = glm::normalize(Poses[6].WorldRotation * InverseRLowerT);
                const core::Quat RelativeR = glm::normalize(glm::inverse(RUpperCanonical) * RLowerCanonical);
                const core::Vec3 RForearmDirection = RelativeR * core::Vec3{1.0f, 0.0f, 0.0f};
                const f32 RBendRad = std::atan2(-RForearmDirection.z, RForearmDirection.x);
                CHECK(RBendRad >= core::ToRadians(DefaultBody.HingeMinAngleDeg - core::Degrees{8.0f}).Value);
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

        CHECK(MinLeftBendRad >= core::ToRadians(DefaultBody.HingeMinAngleDeg - core::Degrees{8.0f}).Value);
        CHECK(MaxLeftBendRad <= MaxElbowRad + glm::radians(8.0f));
        CHECK(MaxOutOfPlaneDeflection < 0.18f);
        CHECK(MaxForearmTwistSin < 0.20f);
        CHECK(ObservedRecoveryA == physics::RagdollState::GettingUpFaceDown);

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
        CHECK(ObservedRecoveryB == physics::RagdollState::GettingUpFaceUp);
    };

    VerifyElbowLimitsAndProneSupine(Hero, 4.0);
    VerifyElbowLimitsAndProneSupine(Bravo, -4.0);

    Engine.Shutdown();
}

TEST_CASE("Ragdoll joints swing loosely, and a tuning change reaches a falling ragdoll", "[physics][ragdoll]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // The largest turn of a knee or an elbow while the body falls down from standing.
    const auto MeasureLargestBendDeg = [](bool StiffenWhileFalling) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-ragdoll-looseness";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Off;
        Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
        Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;

        runtime::Runtime Engine;
        REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        world::World& W = Engine.GetWorld();
        const world::EntityId Mannequin = W.FindEntityByName("Mannequin");
        REQUIRE(Mannequin.IsValid());
        W.SendRequest(physics::RagdollActivateRequest{.Target = W.MakeRef(Mannequin)});
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        if (StiffenWhileFalling) {
            W.Get<physics::RagdollComponent>(Mannequin).JointMaxFrictionTorqueNm = 10000.0f;
        }
        REQUIRE(Engine.StepFrames(2) == 2ULL);

        const auto RotationInParent = [&](usize Limb) {
            const auto Poses = Engine.GetPhysicsWorld().FindRagdollLimbPoses(Mannequin);
            REQUIRE(Poses.size() == physics::RagdollLimbCount);
            return glm::inverse(Poses[Limb - 1u].WorldRotation) * Poses[Limb].WorldRotation;
        };
        constexpr std::array<usize, 4> LowerLimbs{4u, 6u, 8u, 10u};
        std::array<core::Quat, 4> Start{};
        std::ranges::transform(LowerLimbs, Start.begin(), RotationInParent);
        f32 LargestRad = 0.0f;
        for (plana::i32 Tick = 0; Tick < 60; ++Tick) {
            REQUIRE(Engine.StepFrame());
            for (usize Index = 0; Index < LowerLimbs.size(); ++Index) {
                const core::Quat Turned = glm::inverse(Start[Index]) * RotationInParent(LowerLimbs[Index]);
                LargestRad = std::max(LargestRad, 2.0f * std::acos(std::min(1.0f, std::abs(Turned.w))));
            }
        }
        Engine.Shutdown();
        return glm::degrees(LargestRad);
    };

    CHECK(MeasureLargestBendDeg(false) > 60.0f);
    CHECK(MeasureLargestBendDeg(true) < 25.0f);
}

TEST_CASE("A character stands on its own in the tick its ragdoll ends getting up", "[physics][ragdoll]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-ragdoll-get-up";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    world::World& W = Engine.GetWorld();
    const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());

    const auto StartGettingUp = [&] {
        W.SendRequest(physics::RagdollActivateRequest{.Target = W.MakeRef(Hero)});
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        W.SendRequest(physics::RagdollRecoverRequest{.Target = W.MakeRef(Hero)});
        REQUIRE(Engine.StepFrame());
        REQUIRE(RagdollRunOf(W, Hero).IsRecovering());
        REQUIRE(CharacterRunOf(W, Hero).State == physics::CharacterMovementState::RecoveringFromRagdoll);
    };

    StartGettingUp();
    u32 RecoveringTicks = 0;
    while (RagdollRunOf(W, Hero).IsRecovering() && RecoveringTicks < 600) {
        REQUIRE(CharacterRunOf(W, Hero).State == physics::CharacterMovementState::RecoveringFromRagdoll);
        REQUIRE(Engine.StepFrame());
        ++RecoveringTicks;
    }
    const f32 GetUpDurationSec = W.Get<physics::RagdollComponent>(Hero).GetUpDurationSec;
    CHECK(static_cast<f32>(RecoveringTicks) / 60.0f == Catch::Approx(GetUpDurationSec).margin(1.5f / 60.0f));
    CHECK(CharacterRunOf(W, Hero).State == physics::CharacterMovementState::Grounded);

    StartGettingUp();
    W.Remove<physics::RagdollComponent>(Hero);
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(CharacterRunOf(W, Hero).State == physics::CharacterMovementState::Grounded);
    Engine.Shutdown();
}

TEST_CASE("Hitbox query layer, impact-triggered Jolt Ragdoll, & settled Get-Up recovery", "[physics][ragdoll]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-ragdoll";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
    REQUIRE(Engine.StepFrames(6) == 6ULL);

    world::World& WorldRef = Engine.GetWorld();
    physics::PhysicsWorld& Physics = Engine.GetPhysicsWorld();

    const world::EntityId HitboxEntity = WorldRef.Spawn("HeadHitbox");
    WorldRef.AddOrReplace<world::TransformComponent>(
        HitboxEntity,
        world::TransformComponent{.Position = core::WorldPosition64{-8.0, 2.0, 0.0}}
    );
    auto& HitboxRigidBody = WorldRef.AddOrReplace<physics::RigidBodyComponent>(HitboxEntity);
    HitboxRigidBody.MotionKind = physics::BodyMotionKind::Kinematic;
    auto& HitboxCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(HitboxEntity);
    HitboxCollider.Shape = physics::ColliderShapeKind::Sphere;
    HitboxCollider.Layer = physics::HitboxPhysicsLayer;
    HitboxCollider.RadiusM = 0.35f;

    const world::EntityId FallingProp = WorldRef.Spawn("FallingPropThroughHitbox");
    WorldRef.AddOrReplace<world::TransformComponent>(
        FallingProp,
        world::TransformComponent{.Position = core::WorldPosition64{-8.0, 3.0, 0.0}}
    );
    auto& PropRigidBody = WorldRef.AddOrReplace<physics::RigidBodyComponent>(FallingProp);
    PropRigidBody.MotionKind = physics::BodyMotionKind::Dynamic;
    auto& PropCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(FallingProp);
    PropCollider.Shape = physics::ColliderShapeKind::Sphere;
    PropCollider.RadiusM = 0.25f;

    REQUIRE(Engine.StepFrames(2) == 2ULL);

    physics::RaycastQuery DefaultRay{};
    DefaultRay.Origin = core::WorldPosition64{-8.0, 2.0, 2.0};
    DefaultRay.Direction = core::Vec3{0.0f, 0.0f, -1.0f};
    DefaultRay.MaxDistance = 5.0;
    DefaultRay.Filter.LayerMask = Physics.LayerMask({physics::DefaultPhysicsLayer, physics::CharacterPhysicsLayer});
    CHECK_FALSE(Physics.RaycastClosest(DefaultRay).Hit);

    physics::RaycastQuery HitboxRay = DefaultRay;
    HitboxRay.Filter.LayerMask = Physics.LayerBit(physics::HitboxPhysicsLayer);
    const physics::RaycastHit HitboxResult = Physics.RaycastClosest(HitboxRay);
    CHECK(HitboxResult.Hit);
    CHECK(HitboxResult.Entity == HitboxEntity);

    REQUIRE(Engine.StepFrames(45) == 45ULL);
    CHECK(WorldRef.Get<world::TransformComponent>(FallingProp).Position.Y < 1.2);

    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());

    auto* HeroRagdoll = WorldRef.TryGet<physics::RagdollComponent>(Hero);
    REQUIRE(HeroRagdoll != nullptr);
    HeroRagdoll->AutoRecoverWhenSettled = true;
    HeroRagdoll->MinActiveDurationSec = 0.35f;
    HeroRagdoll->SettleRequiredDurationSec = 0.30f;
    HeroRagdoll->GetUpDurationSec = 0.45f;

    WorldRef.SendRequest(
        physics::TeleportRequest{
            .Target = WorldRef.MakeRef(Hero),
            .Position = core::WorldPosition64{0.0, 0.02, -12.0},
            .Rotation = WorldRef.Get<world::TransformComponent>(Hero).Rotation,
        }
    );
    REQUIRE(Engine.StepFrame());
    WorldRef.SendRequest(
        physics::RagdollActivateRequest{
            .Target = WorldRef.MakeRef(Hero),
            .ImpulseNs = core::Vec3{0.0f, 200.0f, -600.0f}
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

    bool SawRecoveryPhase = false;
    bool ReturnedToGrounded = false;
    for (plana::i32 Tick = 0; Tick < 260; ++Tick) {
        REQUIRE(Engine.StepFrame());
        if (RagdollRunOf(WorldRef, Hero).IsRecovering()) {
            SawRecoveryPhase = true;
            const auto AnimationState = WorldRef.Get<anim::LocomotionInputRuntimeComponent>(Hero).Posture;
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

    // A body lying under a table stays on the floor.
    HeroRagdoll->AutoRecoverWhenSettled = false;
    const core::WorldPosition64 FloorPosition = WorldRef.Get<world::TransformComponent>(Hero).Position;
    WorldRef.SendRequest(physics::RagdollActivateRequest{.Target = WorldRef.MakeRef(Hero)});
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    REQUIRE(RagdollRunOf(WorldRef, Hero).IsPhysicsActive());
    const core::WorldPosition64 LyingPosition = Physics.FindRagdollLimbPoses(Hero).front().WorldPosition;
    REQUIRE(LyingPosition.Y < FloorPosition.Y + 0.5);
    const f32 SettledSec = RagdollRunOf(WorldRef, Hero).SettledElapsedSec;
    test::SyncPhysicsFromWorld(Physics, WorldRef, 0.0);
    test::SyncPhysicsToWorld(Physics, WorldRef);
    CHECK(RagdollRunOf(WorldRef, Hero).SettledElapsedSec == SettledSec);
    WorldRef.SendRequest(
        physics::CharacterLaunchRequest{
            .Target = WorldRef.MakeRef(Hero),
            .VelocityMps = core::Vec3{0.0f, 8.0f, 0.0f},
        }
    );
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    CHECK(Physics.FindRagdollLimbPoses(Hero).front().WorldPosition.Y < LyingPosition.Y + 0.05);
    CHECK(CharacterRunOf(WorldRef, Hero).State == physics::CharacterMovementState::Ragdoll);
    const world::EntityId Table = WorldRef.Spawn("Table");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Table,
        world::TransformComponent{
            .Position = core::WorldPosition64{LyingPosition.X, FloorPosition.Y + 0.7, LyingPosition.Z}
        }
    );
    WorldRef.AddOrReplace<physics::ColliderComponent>(Table).HalfExtentsM = core::Vec3{1.0f, 0.02f, 1.0f};
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(WorldRef.Get<world::TransformComponent>(Hero).Position.Y < FloorPosition.Y + 0.1);
    REQUIRE(WorldRef.IsAlive(Table));
    WorldRef.Despawn(Table);

    // 3. Verify a mid-ragdoll edit of the component's body values, Enabled=false recovery, and RemoveComponent
    // Jolt body cleanup (zero leaked ragdoll bodies)!
    *HeroRagdoll = physics::RagdollComponent{};
    WorldRef.SendRequest(
        physics::RagdollActivateRequest{
            .Target = WorldRef.MakeRef(Hero),
            .ImpulseNs = core::Vec3{-120.0f, 90.0f, -180.0f}
        }
    );
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    REQUIRE(RagdollRunOf(WorldRef, Hero).IsPhysicsActive());
    REQUIRE(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);

    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        Hero,
        core::Json{{"Ragdoll", {{"linear_damping_per_sec", 0.65f}, {"total_mass_kg", 88.0f}}}},
        core::FieldFilter::All
    ));
    REQUIRE(Engine.StepFrame());
    CHECK(RagdollRunOf(WorldRef, Hero).IsPhysicsActive());

    // Disabling RagdollComponent mid-flight must destroy Jolt ragdoll bodies and restore Grounded!
    HeroRagdoll->Enabled = false;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Physics.FindRagdollLimbPoses(Hero).empty());
    CHECK(RagdollRunOf(WorldRef, Hero).State == physics::RagdollState::Inactive);
    CHECK(CharacterRunOf(WorldRef, Hero).State != physics::CharacterMovementState::Ragdoll);

    HeroRagdoll->Enabled = true;
    WorldRef.SendRequest(physics::RagdollActivateRequest{.Target = WorldRef.MakeRef(Hero)});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    REQUIRE(Physics.FindRagdollLimbPoses(Hero).size() == physics::RagdollLimbCount);
    WorldRef.Remove<physics::RagdollComponent>(Hero);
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
        Config.Graphics = runtime::GraphicsMode::Off;
        Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
        Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
        Config.RandomSeed = 0x504C414E415F4D35ULL;
        Config.DeterministicClock = true;
        Config.WorkerThreads = WorkerThreads;

        REQUIRE(plana::test::StartPlayerInputGame(OutEngine, Config));

        world::World& W = OutEngine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        const world::EntityId Bravo = W.FindEntityByName("Mannequin");
        REQUIRE(Hero.IsValid());
        REQUIRE(Bravo.IsValid());

        for (usize Tick = 0; Tick < Script.size(); ++Tick) {
            if (Tick == 150u) {
                W.SendRequest(anim::AnimationActionRequest{.Target = W.MakeRef(Hero), .StateName = "Rolling"_id});
                W.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).CurrentTimeSec = 0.0f;
            }
            if (Tick == 220u) {
                // Trigger simultaneous Jolt Ragdolls with asymmetric impulses on Hero & Bravo!
                auto* HeroRagdoll = W.TryGet<physics::RagdollComponent>(Hero);
                HeroRagdoll->MinActiveDurationSec = 0.45f;
                HeroRagdoll->SettleRequiredDurationSec = 0.35f;
                HeroRagdoll->GetUpDurationSec = 0.55f;
                W.SendRequest(
                    physics::RagdollActivateRequest{
                        .Target = W.MakeRef(Hero),
                        .ImpulseNs = core::Vec3{-165.0f, 85.0f, -290.0f}
                    }
                );

                auto* BravoRagdoll = W.TryGet<physics::RagdollComponent>(Bravo);
                BravoRagdoll->MinActiveDurationSec = 0.55f;
                BravoRagdoll->SettleRequiredDurationSec = 0.40f;
                BravoRagdoll->GetUpDurationSec = 0.60f;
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
        WorldA.Get<world::TransformComponent>(HeroA).Position.DistanceSquaredTo(core::WorldPosition64{0.0, 0.0, 0.0}) >
        25.0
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
            CHECK(RagdollA->ActiveElapsedSec == RagdollB->ActiveElapsedSec);
            CHECK(RagdollA->SettledElapsedSec == RagdollB->SettledElapsedSec);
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

TEST_CASE("One limb that tips over late does not keep a lying ragdoll from settling", "[physics][ragdoll]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-ragdoll-settling";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
    REQUIRE(Engine.StepFrames(8) == 8ULL);
    world::World& W = Engine.GetWorld();
    const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    auto& Ragdoll = W.Get<physics::RagdollComponent>(Hero);
    Ragdoll.AutoRecoverWhenSettled = false;
    const core::Quat Rotation = W.Get<world::TransformComponent>(Hero).Rotation;

    for (i32 Shove = 0; Shove < 12; ++Shove) {
        CAPTURE(Shove);
        const core::Vec3 Direction = core::YawForward(static_cast<f32>(Shove) * std::numbers::pi_v<f32> / 6.0f);
        W.SendRequest(
            physics::TeleportRequest{
                .Target = W.MakeRef(Hero),
                .Position = core::WorldPosition64{0.0, 0.02, -12.0},
                .Rotation = Rotation,
            }
        );
        REQUIRE(Engine.StepFrame());
        W.SendRequest(
            physics::RagdollActivateRequest{
                .Target = W.MakeRef(Hero),
                .ImpulseNs = Direction * 600.0f + core::Axis::Up * 200.0f,
            }
        );
        REQUIRE(Engine.StepFrames(60) == 60ULL);
        i32 SlowTicks = 0;
        for (i32 Tick = 0; Tick < 180; ++Tick) {
            REQUIRE(Engine.StepFrame());
            // At this speed every limb moves less than 2 mm in a tick, however fast a forearm turns.
            if (RagdollRunOf(W, Hero).MaxLimbLinearSpeedMps < 0.1f) {
                ++SlowTicks;
                CHECK(RagdollRunOf(W, Hero).SettledElapsedSec > 0.0f);
            }
        }
        CHECK(SlowTicks > 30);

        Ragdoll.Enabled = false;
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        Ragdoll.Enabled = true;
    }
    Engine.Shutdown();
}

TEST_CASE("A ragdoll request for an entity without a Ragdoll says why nothing falls", "[physics][ragdoll]") {
    const plana::test::ScopedConsoleSilence Quiet;
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(plana::test::MakeHeadlessConfig("plana-ragdoll-missing-test")));
    plana::world::World& World = Engine.GetWorld();
    const plana::world::EntityId Enemy = World.Spawn("Enemy");
    plana::test::RecordedLog Log(plana::core::LogCategory::Gameplay);
    World.SendRequest(plana::physics::RagdollActivateRequest{.Target = World.MakeRef(Enemy)});
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(Log.Count(World.GetUuid(Enemy).ToString(), "no enabled Ragdoll") == 1);
}
