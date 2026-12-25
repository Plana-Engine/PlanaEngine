#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/ScopeExit.h"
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
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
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

    const auto* BravoFoot = WorldRef.TryGet<anim::FootPlacementRuntimeComponent>(Bravo);
    REQUIRE(BravoFoot != nullptr);
    CHECK(BravoFoot->Active);
    CHECK(BravoFoot->Weight > 0.70f);
    CHECK(BravoFoot->PelvisHeightOffsetM < -0.10f);
    CHECK(BravoFoot->LeftFootTargetModelM.y > BravoFoot->RightFootTargetModelM.y + 0.12f);

    // 2. Move the mannequin onto the 14-degree IkSlopeRamp -> verify slope normal alignment!
    {
        auto Edited = WorldRef.Get<world::TransformComponent>(Bravo);
        Edited.Position = core::WorldPosition64{3.2, 0.38, 1.0};
        WorldRef.Set(Bravo, Edited);
    }
    REQUIRE(Engine.StepFrames(12) == 12ULL);
    CHECK(std::abs(BravoFoot->LeftFootModelNormal.z) > 0.12f);
    CHECK(BravoFoot->LeftFootModelNormal.y < 0.99f);

    auto* HeroLookAt = WorldRef.TryGet<anim::LookAtIkComponent>(Hero);
    auto* HeroHand = WorldRef.TryGet<anim::HandIkComponent>(Hero);
    REQUIRE(HeroLookAt != nullptr);
    REQUIRE(HeroHand != nullptr);
    WorldRef.Get<anim::AnimatorComponent>(Hero).UpperBodyWeight = 0.0f;

    const asset::HumanoidAvatarData* HeroAvatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Hero);
    REQUIRE(HeroAvatar != nullptr);
    const i32 HeadIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::Head);
    REQUIRE(HeadIndex >= 0);
    const core::Quat InverseHeadTPose =
        glm::inverse(HeroAvatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].TPoseModelRotation);
    const auto EvaluateHeadGazeDirection = [&]() -> core::Vec3 {
        const core::Mat4& HeadMatrix =
            plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Hero)[static_cast<usize>(HeadIndex)];
        const core::Quat HeadRotation = glm::normalize(glm::quat_cast(core::Mat3{HeadMatrix}));
        return glm::normalize((HeadRotation * InverseHeadTPose) * core::Axis::Forward);
    };

    HeroLookAt->Weight = 1.0f;
    HeroLookAt->TargetWorld = core::WorldPosition64{-2.5, 1.50, -2.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec3 HeadForwardLeft = EvaluateHeadGazeDirection();

    HeroLookAt->TargetWorld = core::WorldPosition64{3.5, 1.50, -2.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec3 HeadForwardRight = EvaluateHeadGazeDirection();
    CHECK(HeadForwardLeft.x < -0.15f);
    CHECK(HeadForwardRight.x > 0.15f);

    HeroLookAt->TargetWorld = core::WorldPosition64{0.4, 1.50, 5.0};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec3 HeadForwardClamped = EvaluateHeadGazeDirection();
    CHECK(HeadForwardClamped.z < 0.35f);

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
                .Rotation = glm::angleAxis(glm::radians(25.0f), core::Vec3{0.0f, 1.0f, 0.0f}),
            },
        };
        std::vector<core::Mat4> ModelMatrices;
        std::vector<core::Mat4> SkinMatrices;
        anim::ComputeModelAndSkinningMatrices(LookSkeleton, Poses, ModelMatrices, SkinMatrices);

        const f32 DesiredYaw = glm::radians(25.0f);
        anim::SolveLookAtIk(
            LookSkeleton,
            Poses,
            ModelMatrices,
            SkinMatrices,
            anim::LookAtIkTarget{
                .Enabled = true,
                .HeadJointIndex = 0,
                .TargetModelPosition = core::Vec3{-2.0f * std::sin(DesiredYaw), 1.5f, -2.0f * std::cos(DesiredYaw)},
                .Weight = 1.0f,
            }
        );
        const core::Vec3 AimForward = Poses[0].Rotation * core::Axis::Forward;
        CHECK(core::YawOf(AimForward) == Catch::Approx(DesiredYaw).margin(1e-3f));
    }

    {
        std::vector<std::string> Errors;
        const u64 Sink = core::Logger::AddSink([&Errors](const core::LogRecord& Record) {
            if (Record.Level == core::LogLevel::Error) {
                Errors.emplace_back(Record.Message);
            }
        });
        const core::ScopeExit RemoveSink([Sink] {
            core::Logger::RemoveSink(Sink);
        });
        HeroLookAt->TargetWorld = core::WorldPosition64{std::numeric_limits<f64>::quiet_NaN(), 1.50, -2.0};
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        asset::AssetManager& Assets = Engine.GetAssetManager();
        const asset::SkeletonLease SkeletonLease =
            Assets.LoadSkeletonSync(WorldRef.Get<anim::SkinnedMeshComponent>(Hero).SkeletonAssetPath.GetPath());
        const asset::SkeletonAssetPtr HeroSkeleton = Assets.GetSkeleton(SkeletonLease.Get());
        REQUIRE(HeroSkeleton != nullptr);
        const auto& HeroPoses = WorldRef.Get<anim::SkinnedMeshRuntimeComponent>(Hero).LocalPoses;
        CHECK(
            HeroPoses[static_cast<usize>(HeadIndex)].Rotation ==
            HeroSkeleton->Joints[static_cast<usize>(HeadIndex)].BindRotation
        );
        CHECK(std::ranges::all_of(plana::anim::FindModelSpaceMatrices(WorldRef, Hero), [](const core::Mat4& Matrix) {
            return core::IsFiniteVec3(core::Vec3{Matrix[0]}) && core::IsFiniteVec3(core::Vec3{Matrix[3]});
        }));
        REQUIRE(Errors.size() == 1u);
        CHECK(Errors[0].contains("shows the rest pose"));
        CHECK(Errors[0].contains(HeroSkeleton->LogicalPath));

        HeroLookAt->TargetWorld = core::WorldPosition64{-2.5, 1.50, -2.0};
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        CHECK(EvaluateHeadGazeDirection().x < -0.15f);
    }

    const i32 LeftHandIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::LeftHand);
    const i32 RightHandIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::RightHand);
    REQUIRE(LeftHandIndex >= 0);
    REQUIRE(RightHandIndex >= 0);
    const auto EvaluateHandHeights = [&]() -> core::Vec2 {
        const std::span<const core::Mat4> Matrices = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Hero);
        return core::Vec2{
            Matrices[static_cast<usize>(LeftHandIndex)][3].y,
            Matrices[static_cast<usize>(RightHandIndex)][3].y,
        };
    };

    HeroLookAt->Weight = 0.0f;
    HeroHand->Weight = 1.0f;
    HeroHand->LeftTargetModelM = core::Vec3{-0.18f, 1.02f, -0.42f};
    HeroHand->RightTargetModelM = core::Vec3{0.18f, 1.02f, -0.42f};
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec2 LowHandHeights = EvaluateHandHeights();

    HeroHand->LeftTargetModelM.y += 0.2f;
    HeroHand->RightTargetModelM.y += 0.2f;
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    const core::Vec2 HighHandHeights = EvaluateHandHeights();

    CHECK(HighHandHeights.x - LowHandHeights.x > 0.1f);
    CHECK(HighHandHeights.y - LowHandHeights.y > 0.1f);

    Engine.Shutdown();
}
