#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <span>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("Foot Placement IK, Slope Ankle Normal, Look-At Cone Clamp, & Hand IK targets", "[physics][ik]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-ik";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(20) == 20ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Bravo = WorldRef.FindEntityByName("Mannequin");
    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Bravo.IsValid());
    REQUIRE(Hero.IsValid());

    // 1. Asymmetric stair step Foot Placement IK + Pelvis height drop on the mannequin!
    const auto* BravoFoot = WorldRef.TryGet<anim::FootPlacementRuntimeComponent>(Bravo);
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

    const asset::HumanoidAvatarData* HeroAvatar = Engine.GetAnimationEngine().FindEntityAvatar(Hero);
    REQUIRE(HeroAvatar != nullptr);
    const i32 HeadIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::Head);
    REQUIRE(HeadIndex >= 0);
    const core::Quat InverseHeadTPose =
        glm::inverse(HeroAvatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].TPoseModelRotation);
    const auto EvaluateHeadGazeDirection = [&]() -> core::Vec3 {
        const core::Mat4& HeadMatrix =
            Engine.GetAnimationEngine().FindModelSpaceMatrices(Hero)[static_cast<usize>(HeadIndex)];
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

    // 4. Hand IK: with full weight both hands follow their model-space targets, so raising the targets raises the
    // hands (a game drives these targets, e.g. onto a lever or a ledge).
    const i32 LeftHandIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::LeftHand);
    const i32 RightHandIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::RightHand);
    REQUIRE(LeftHandIndex >= 0);
    REQUIRE(RightHandIndex >= 0);
    const auto EvaluateHandHeights = [&]() -> core::Vec2 {
        const std::span<const core::Mat4> Matrices = Engine.GetAnimationEngine().FindModelSpaceMatrices(Hero);
        return core::Vec2{
            Matrices[static_cast<usize>(LeftHandIndex)][3].y,
            Matrices[static_cast<usize>(RightHandIndex)][3].y,
        };
    };

    HeroLookAt->Enabled = false;
    HeroHand->Enabled = true;
    HeroHand->Weight = 1.0f;
    HeroHand->LeftTargetModel = core::Vec3{0.18f, 1.02f, 0.42f};
    HeroHand->RightTargetModel = core::Vec3{-0.18f, 1.02f, 0.42f};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec2 LowHandHeights = EvaluateHandHeights();

    HeroHand->LeftTargetModel.y += 0.2f;
    HeroHand->RightTargetModel.y += 0.2f;
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec2 HighHandHeights = EvaluateHandHeights();

    CHECK(HighHandHeights.x - LowHandHeights.x > 0.1f);
    CHECK(HighHandHeights.y - LowHandHeights.y > 0.1f);

    Engine.Shutdown();
}
