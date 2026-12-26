#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "GameplayWriteKey.h"
#include "TestAgentTools.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/PathText.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

// Two characters with their own skeletons that play the same animation graph.
struct TwoRigs {
    plana::core::JobSystem Jobs;
    plana::platform::VirtualFileSystem Vfs;
    plana::asset::AssetManager Assets;
    plana::anim::AnimationEngine AnimationEngine;
    plana::world::World World;
    plana::world::EntityId Mpfb;
    plana::world::EntityId Vroid;

    TwoRigs() {
        using namespace plana;
        Jobs.Initialize(2);
        Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
        REQUIRE(Assets.Initialize(Vfs, Jobs));
        AnimationEngine.GetAnimationGraphs().SetFileSystem(&Vfs);
        anim::AnimationEngine::RegisterComponents(World);
        Mpfb = SpawnCharacter("MpfbRef", "engine://models/mpfb2_human/mpfb2_human.glb");
        Vroid = SpawnCharacter("VroidHeroineRetargeted", "engine://models/vroid_sample_a/vroid_sample_a.vrm");
        World.Get<world::MeshComponent>(Vroid).MeshAssetPath =
            core::MeshPath("engine://models/vroid_sample_a/vroid_sample_a.vrm");
        Tick(1.0f / 60.0f);
        REQUIRE_FALSE(anim::FindModelSpaceMatrices(World, Mpfb).empty());
        REQUIRE_FALSE(anim::FindModelSpaceMatrices(World, Vroid).empty());
        REQUIRE(anim::FindEntityAvatar(World, Mpfb) != nullptr);
        REQUIRE(anim::FindEntityAvatar(World, Vroid) != nullptr);
    }
    TwoRigs(const TwoRigs&) = delete;
    TwoRigs& operator=(const TwoRigs&) = delete;
    ~TwoRigs() {
        Assets.Shutdown();
        Jobs.Shutdown();
    }

    plana::world::EntityId SpawnCharacter(const std::string& Name, const std::string& ModelFolder) {
        using namespace plana;
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
        Mesh.SkeletonAssetPath = core::SkeletonPath(core::PathText{ModelFolder + "/skeleton"});
        Mesh.AvatarAssetPath = core::AvatarPath(core::PathText{ModelFolder + "/avatar"});
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
            core::AnimationGraphPath(test::BlendSpaceGraph);
        return Entity;
    }

    void Tick(plana::f32 DeltaSec) {
        plana::test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, DeltaSec);
    }

    void WalkVroidForward() {
        using namespace plana;
        auto& Motion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Vroid);
        Motion.LocalMoveVelocityXzMps = core::Vec2{0.0f, -2.5f};  // [x, z] character frame: forward -Z
        Motion.LocomotionSpeedMps = 2.5f;
        auto& Animator = World.Get<anim::AnimatorComponent>(Vroid);
        Animator.UpperBodyAction = {};
        Animator.UpperBodyWeight = 0.0f;
        Tick(0.10f);
    }
};

}  // namespace

TEST_CASE("2D blend space weights are 1 at a sample and always add up to 1", "[anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
    anim::AnimationEngine AnimationEngine;
    AnimationEngine.GetAnimationGraphs().SetFileSystem(&Vfs);
    const std::shared_ptr<const anim::AnimationGraph> Graph =
        AnimationEngine.GetAnimationGraphs().GetOrLoad(test::BlendSpaceGraph);
    REQUIRE(Graph != nullptr);
    REQUIRE(Graph->LocomotionSamples2D.size() >= 6u);

    std::vector<f32> Weights;
    for (usize SampleIndex = 0; SampleIndex < Graph->LocomotionSamples2D.size(); ++SampleIndex) {
        anim::EvaluateBlendSpace2DWeights(
            Graph->LocomotionSamples2D,
            Graph->LocomotionSamples2D[SampleIndex].VelocityLocal,
            Weights
        );
        REQUIRE(Weights.size() == Graph->LocomotionSamples2D.size());
        CHECK(Weights[SampleIndex] == Catch::Approx(1.0f).margin(1e-4f));
    }

    for (plana::i32 X = -3; X <= 3; ++X) {
        for (plana::i32 Z = -3; Z <= 3; ++Z) {
            const core::Vec2 Query{static_cast<f32>(X) * 1.3f, static_cast<f32>(Z) * 1.9f};
            anim::EvaluateBlendSpace2DWeights(Graph->LocomotionSamples2D, Query, Weights);
            f32 Sum = 0.0f;
            for (const f32 W : Weights) {
                CHECK(W >= -1e-6f);
                CHECK(W <= 1.0001f);
                Sum += W;
            }
            CHECK(Sum == Catch::Approx(1.0f).margin(1e-4f));
        }
    }
}

TEST_CASE("Two rigs with different rest poses take the same pose from one graph", "[anim][retarget]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    TwoRigs Rigs;
    world::World& World = Rigs.World;
    const auto MpfbPalette = plana::anim::FindSkinningPalette(World, Rigs.Mpfb);
    const auto VroidPalette = plana::anim::FindSkinningPalette(World, Rigs.Vroid);
    const auto MpfbModel = plana::anim::FindModelSpaceMatrices(World, Rigs.Mpfb);
    const auto VroidModel = plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid);
    REQUIRE_FALSE(MpfbPalette.empty());
    REQUIRE_FALSE(VroidPalette.empty());
    REQUIRE_FALSE(MpfbModel.empty());
    REQUIRE_FALSE(VroidModel.empty());

    for (const core::Mat4& Matrix : VroidPalette) {
        for (plana::i32 C = 0; C < 4; ++C) {
            for (plana::i32 R = 0; R < 4; ++R) {
                REQUIRE(std::isfinite(Matrix[C][R]));
            }
        }
    }

    const asset::HumanoidAvatarData* MpfbAvatar = plana::anim::FindEntityAvatar(World, Rigs.Mpfb);
    const asset::HumanoidAvatarData* VroidAvatar = plana::anim::FindEntityAvatar(World, Rigs.Vroid);
    REQUIRE(MpfbAvatar != nullptr);
    REQUIRE(VroidAvatar != nullptr);

    const i32 MpfbHead = MpfbAvatar->FindJointIndex(asset::HumanoidBoneId::Head);
    const i32 VroidHead = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::Head);
    REQUIRE(MpfbHead >= 0);
    REQUIRE(VroidHead >= 0);
    const f32 MpfbHeadY = MpfbModel[static_cast<usize>(MpfbHead)][3].y;
    const f32 VroidHeadY = VroidModel[static_cast<usize>(VroidHead)][3].y;
    CHECK(MpfbHeadY > VroidHeadY + 0.12f);

    const auto ComputeArmSlope = [](const asset::HumanoidAvatarData& Avatar,
                                    std::span<const core::Mat4> ModelMatrices) {
        const i32 Shoulder = Avatar.FindJointIndex(asset::HumanoidBoneId::LeftUpperArm);
        const i32 Hand = Avatar.FindJointIndex(asset::HumanoidBoneId::LeftHand);
        const core::Vec3 P0{ModelMatrices[static_cast<usize>(Shoulder)][3]};
        const core::Vec3 P1{ModelMatrices[static_cast<usize>(Hand)][3]};
        const core::Vec3 Direction = glm::normalize(P1 - P0);
        return Direction.y;
    };
    const f32 MpfbArmDirectionY = ComputeArmSlope(*MpfbAvatar, MpfbModel);
    const f32 VroidArmDirectionY = ComputeArmSlope(*VroidAvatar, VroidModel);
    CHECK(std::abs(MpfbArmDirectionY - VroidArmDirectionY) < 0.18f);

    const i32 VroidElbow = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftLowerArm);
    const i32 VroidHand = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftHand);
    const i32 VroidIndex1 = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftIndexProximal);
    const i32 VroidIndex3 = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftIndexDistal);
    REQUIRE(VroidElbow >= 0);
    REQUIRE(VroidHand >= 0);
    REQUIRE(VroidIndex1 >= 0);
    REQUIRE(VroidIndex3 >= 0);
    const core::Vec3 ForearmDirection = glm::normalize(
        core::Vec3{VroidModel[static_cast<usize>(VroidHand)][3]} -
        core::Vec3{VroidModel[static_cast<usize>(VroidElbow)][3]}
    );
    const core::Vec3 FingerDirection = glm::normalize(
        core::Vec3{VroidModel[static_cast<usize>(VroidIndex3)][3]} -
        core::Vec3{VroidModel[static_cast<usize>(VroidIndex1)][3]}
    );
    CHECK(glm::dot(ForearmDirection, FingerDirection) > 0.55f);
}

TEST_CASE("An upper body layer at full weight replaces the pose of a joint, not adds to it", "[anim]") {
    using namespace plana;
    asset::SkeletonAssetData OneJointSkeleton{};
    OneJointSkeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "RotatedJoint",
            .ParentIndex = -1,
            .BindRotation = glm::angleAxis(glm::half_pi<f32>(), core::Vec3{1.0f, 0.0f, 0.0f}),
        }
    );
    const core::Quat NonIdentityRef =
        glm::normalize(glm::angleAxis(0.85f, glm::normalize(core::Vec3{0.6f, 0.8f, 0.0f})));
    const core::Quat ExpectedLayer =
        glm::normalize(glm::angleAxis(0.42f, glm::normalize(core::Vec3{-0.3f, 0.4f, 0.86f})));
    std::vector<anim::JointLocalTransform> BasePose = {
        anim::JointLocalTransform{.Rotation = NonIdentityRef},
    };
    const std::array<anim::JointLocalTransform, 1> RefPose = {
        anim::JointLocalTransform{.Rotation = NonIdentityRef},
    };
    const std::array<anim::JointLocalTransform, 1> LayerPose = {
        anim::JointLocalTransform{.Rotation = ExpectedLayer},
    };
    const std::array<f32, 1> FullMask = {1.0f};
    anim::ApplyUpperBodyLayerBlend(OneJointSkeleton, LayerPose, FullMask, 1.0f, true, BasePose, RefPose);
    CHECK(std::abs(glm::dot(BasePose[0].Rotation, ExpectedLayer)) == Catch::Approx(1.0f).margin(1e-5f));
}

TEST_CASE("Upper body actions move the arms and chest and leave the feet", "[anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    TwoRigs Rigs;
    world::World& World = Rigs.World;
    const asset::HumanoidAvatarData* VroidAvatar = plana::anim::FindEntityAvatar(World, Rigs.Vroid);
    auto* VroidAnimation = World.TryGet<anim::AnimatorComponent>(Rigs.Vroid);
    Rigs.WalkVroidForward();
    const i32 RightFootIndex = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
    const i32 RightHandIndex = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightHand);
    const i32 ChestIndex = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::Chest);
    REQUIRE(RightFootIndex >= 0);
    REQUIRE(RightHandIndex >= 0);
    REQUIRE(ChestIndex >= 0);

    const core::Vec3 BaseFootPosition{
        plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid)[static_cast<usize>(RightFootIndex)][3]
    };
    const core::Vec3 BaseHandPosition{
        plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid)[static_cast<usize>(RightHandIndex)][3]
    };
    const core::Quat BaseChestRotation =
        glm::quat_cast(plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid)[static_cast<usize>(ChestIndex)]);

    VroidAnimation->UpperBodyAction = "Wave"_id;
    VroidAnimation->UpperBodyWeight = 1.0f;
    World.Get<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Rigs.Vroid).UpperBodyTimeSec = 0.25f;
    Rigs.Tick(0.0f);

    const core::Vec3 MaskedFootPosition{
        plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid)[static_cast<usize>(RightFootIndex)][3]
    };
    const core::Vec3 MaskedHandPosition{
        plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid)[static_cast<usize>(RightHandIndex)][3]
    };
    CHECK(glm::distance(BaseFootPosition, MaskedFootPosition) < 1e-4f);
    CHECK(glm::distance(BaseHandPosition, MaskedHandPosition) > 0.15f);

    VroidAnimation->UpperBodyAction = "HitRecoil"_id;
    VroidAnimation->UpperBodyWeight = 1.0f;
    Rigs.Tick(0.0f);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Rigs.Vroid).UpperBodyTimeSec == 0.0f);
    World.Get<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Rigs.Vroid).UpperBodyTimeSec = 0.12f;
    Rigs.Tick(0.0f);

    const core::Vec3 AdditiveFootPosition{
        plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid)[static_cast<usize>(RightFootIndex)][3]
    };
    const core::Quat AdditiveChestRotation =
        glm::quat_cast(plana::anim::FindModelSpaceMatrices(World, Rigs.Vroid)[static_cast<usize>(ChestIndex)]);
    CHECK(glm::distance(BaseFootPosition, AdditiveFootPosition) < 1e-4f);
    CHECK(std::abs(glm::dot(BaseChestRotation, AdditiveChestRotation)) < 0.999f);
}

TEST_CASE("A walking character sends footsteps and carries what is attached to its sockets and joints", "[anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    TwoRigs Rigs;
    world::World& World = Rigs.World;
    const asset::HumanoidAvatarData* VroidAvatar = plana::anim::FindEntityAvatar(World, Rigs.Vroid);
    Rigs.WalkVroidForward();
    const world::EntityId Baton = World.Spawn("TestBaton");
    World.AddOrReplace<world::TransformComponent>(
        Baton,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.10, 0.0}}
    );
    World.AddOrReplace<world::ChildOfComponent>(
        Baton,
        world::ChildOfComponent{.Parent = World.MakeRef(World.FindEntityByName("VroidHeroineRetargeted"))}
    );
    World.AddOrReplace<world::BoneSocketComponent>(Baton).SocketName = "RightHandSocket"_id;
    const world::EntityId Tip = World.Spawn("TestBatonTip");
    World.AddOrReplace<world::TransformComponent>(
        Tip,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.20, 0.0}}
    );
    World.AddOrReplace<world::ChildOfComponent>(Tip, world::ChildOfComponent{.Parent = World.MakeRef(Baton)});

    const std::string& HipsJointName = VroidAvatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].JointName;
    REQUIRE_FALSE(HipsJointName.empty());
    REQUIRE(VroidAvatar->FindSocket(HipsJointName) == nullptr);
    const world::EntityId JointFallback = World.Spawn("TestJointFallback");
    World.AddOrReplace<world::TransformComponent>(JointFallback);
    World.AddOrReplace<world::ChildOfComponent>(
        JointFallback,
        world::ChildOfComponent{.Parent = World.MakeRef(Rigs.Vroid)}
    );
    World.AddOrReplace<world::BoneSocketComponent>(JointFallback).SocketName = core::StringId::FromText(HipsJointName);

    bool SawLeftFootstep = false;
    bool SawRightFootstep = false;
    for (plana::i32 Tick = 0; Tick < 90; ++Tick) {
        World.ClearMessages();
        Rigs.Tick(1.0f / 60.0f);
        for (const anim::AnimationNotifyMessage& Ev : World.ReadMessages<anim::AnimationNotifyMessage>()) {
            if (World.Resolve(Ev.Source) == Rigs.Vroid && Ev.EventName == "FootstepLeft"_id) {
                SawLeftFootstep = true;
            }
            if (World.Resolve(Ev.Source) == Rigs.Vroid && Ev.EventName == "FootstepRight"_id) {
                SawRightFootstep = true;
            }
        }
    }
    CHECK(SawLeftFootstep);
    CHECK(SawRightFootstep);
    REQUIRE(World.Get<world::BoneSocketRuntimeComponent>(Baton).Found);
    REQUIRE(World.Get<world::BoneSocketRuntimeComponent>(JointFallback).Found);
    CHECK(World.Get<world::GlobalTransformComponent>(JointFallback).Position.Y > 0.50);
    CHECK(World.Get<world::GlobalTransformComponent>(Baton).Position.Y > 0.60);
    CHECK(World.Get<world::TransformComponent>(Baton).Position.Y == 0.10);
    const auto* BatonGlobal = World.TryGet<world::GlobalTransformComponent>(Baton);
    const core::Vec3 TipOffset{
        World.Get<world::GlobalTransformComponent>(Tip).Position.OffsetFrom(BatonGlobal->Position)
    };
    CHECK(
        glm::distance(TipOffset, BatonGlobal->Rotation * (BatonGlobal->Scale * core::Vec3{0.0f, 0.20f, 0.0f})) < 1e-4f
    );
}

TEST_CASE("Retargeted hips travel as far as the legs are long, however high the hips joint sits", "[anim][retarget]") {
    using namespace plana;
    using enum asset::HumanoidBoneId;

    const auto MakeSkeleton = [](u64 Hash, f32 HipsHeightM, f32 LegLengthM) {
        asset::SkeletonAssetData Skeleton{};
        Skeleton.ContentHash = core::Uuid{Hash, Hash};
        const auto AddJoint = [&](const char* Name, i32 Parent, f32 HeightOverParentM) {
            Skeleton.Joints.push_back(
                asset::SkeletonJointDescription{
                    .Name = Name,
                    .ParentIndex = Parent,
                    .BindTranslation = core::Vec3{0.0f, HeightOverParentM, 0.0f},
                }
            );
        };
        AddJoint("Hips", -1, HipsHeightM);
        AddJoint("Thigh", 0, LegLengthM - HipsHeightM);
        AddJoint("Calf", 1, -LegLengthM * 0.5f);
        AddJoint("Foot", 2, -LegLengthM * 0.5f);
        return Skeleton;
    };
    const auto MakeAvatar = [](f32 HipsHeightM) {
        asset::HumanoidAvatarData Avatar{};
        Avatar.ReferenceHipsHeightM = HipsHeightM;
        i32 Joint = 0;
        for (const asset::HumanoidBoneId Bone : {Hips, LeftUpperLeg, LeftLowerLeg, LeftFoot}) {
            Avatar.Bones[static_cast<usize>(Bone)].JointIndex = Joint++;
        }
        return Avatar;
    };
    const asset::SkeletonAssetData Source = MakeSkeleton(1u, 0.88f, 0.8f);
    const asset::SkeletonAssetData Target = MakeSkeleton(2u, 1.1f, 0.84f);
    const asset::HumanoidAvatarData SourceAvatar = MakeAvatar(0.88f);
    const asset::HumanoidAvatarData TargetAvatar = MakeAvatar(1.1f);
    const anim::RetargetRigPair Pair = anim::BuildRetargetRigPair(&Source, SourceAvatar, Target, TargetAvatar);
    CHECK(Pair.LegLengthScale == Catch::Approx(0.84f / 0.8f));
}

TEST_CASE("Retargeting builds one rig pair per target avatar on the same skeleton", "[anim][retarget]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const auto MakeHipsSkeleton = [](u64 Hash) {
        asset::SkeletonAssetData Skeleton{};
        Skeleton.ContentHash = core::Uuid{Hash, Hash};
        Skeleton.Joints.push_back(
            asset::SkeletonJointDescription{
                .Name = "Hips",
                .ParentIndex = -1,
                .BindTranslation = core::Vec3{0.0f, 0.94f, 0.0f},
            }
        );
        return Skeleton;
    };
    const auto MakeHipsAvatar = [](const char* SkeletonPath, const core::Quat& TPose) {
        asset::HumanoidAvatarData Avatar{};
        Avatar.SkeletonLogicalPath = SkeletonPath;
        Avatar.ReferenceHipsHeightM = 0.94f;
        asset::HumanoidBoneMapping& Hips = Avatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)];
        Hips.JointName = "Hips";
        Hips.JointIndex = 0;
        Hips.BindModelRotation = TPose;
        Hips.TPoseModelRotation = TPose;
        return Avatar;
    };
    const char* SourceSkeletonPath = "engine://test_retarget_pair/source_skeleton";
    const char* TargetSkeletonPath = "engine://test_retarget_pair/target_skeleton";
    const char* ClipPath = "engine://test_retarget_pair/anim_Lean";
    const core::Quat Identity{1.0f, 0.0f, 0.0f, 0.0f};
    Assets.RegisterMemorySkeleton(SourceSkeletonPath, MakeHipsSkeleton(1u));
    Assets.RegisterMemorySkeleton(TargetSkeletonPath, MakeHipsSkeleton(2u));
    Assets.RegisterMemoryAvatar(
        "engine://test_retarget_pair/source_avatar",
        MakeHipsAvatar(SourceSkeletonPath, Identity)
    );
    Assets.RegisterMemoryAvatar(
        "engine://test_retarget_pair/plain_avatar",
        MakeHipsAvatar(TargetSkeletonPath, Identity)
    );
    Assets.RegisterMemoryAvatar(
        "engine://test_retarget_pair/turned_avatar",
        MakeHipsAvatar(TargetSkeletonPath, glm::angleAxis(glm::half_pi<f32>(), core::Vec3{0.0f, 1.0f, 0.0f}))
    );

    const core::Quat Lean = glm::angleAxis(0.6f, core::Vec3{1.0f, 0.0f, 0.0f});
    asset::AnimationAssetData LeanClip{};
    LeanClip.ClipName = "Lean";
    LeanClip.SourceAvatarPath = "engine://test_retarget_pair/source_avatar";
    LeanClip.DurationSec = 1.0f;
    LeanClip.KeyframeTimes = {0.0f, 1.0f};
    LeanClip.KeyframeValues = {Lean.x, Lean.y, Lean.z, Lean.w, Lean.x, Lean.y, Lean.z, Lean.w};
    LeanClip.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = 0u,
            .TargetProperty = asset::AnimationTargetProperty::Rotation,
            .Interpolation = asset::AnimationInterpolation::Linear,
            .SampleCount = 2u,
            .FirstTimeIndex = 0u,
            .FirstValueIndex = 0u,
        }
    );
    Assets.RegisterMemoryAnimation(ClipPath, LeanClip);

    const auto SpawnRetargeted = [&](world::World& World, const char* AvatarPath) {
        const world::EntityId Entity = World.Spawn(AvatarPath);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
        Mesh.SkeletonAssetPath = core::SkeletonPath(core::PathText{TargetSkeletonPath});
        Mesh.AvatarAssetPath = core::AvatarPath(core::PathText{AvatarPath});
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        World.AddOrReplace<anim::AnimationClipPlayerComponent>(Entity).ClipAssetPath =
            core::AnimationClipPath(core::PathText{ClipPath});
        return Entity;
    };
    const auto HipsRotation = [](const world::World& World, world::EntityId Entity) {
        const auto Matrices = plana::anim::FindModelSpaceMatrices(World, Entity);
        REQUIRE(Matrices.size() == 1u);
        return glm::quat_cast(Matrices[0]);
    };
    const auto SameRotation = [](const core::Quat& A, const core::Quat& B) {
        return std::abs(glm::dot(A, B)) > 0.99999f;
    };
    const auto PoseAlone = [&](const char* AvatarPath) {
        anim::AnimationEngine Engine;
        world::World World;
        anim::AnimationEngine::RegisterComponents(World);
        const world::EntityId Entity = SpawnRetargeted(World, AvatarPath);
        test::RunAnimationTick(Engine, World, Assets, Jobs, 1.0f / 60.0f);
        return HipsRotation(World, Entity);
    };
    const core::Quat PlainAlone = PoseAlone("engine://test_retarget_pair/plain_avatar");
    const core::Quat TurnedAlone = PoseAlone("engine://test_retarget_pair/turned_avatar");
    REQUIRE_FALSE(SameRotation(PlainAlone, TurnedAlone));

    anim::AnimationEngine Shared;
    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Plain = SpawnRetargeted(World, "engine://test_retarget_pair/plain_avatar");
    const world::EntityId Turned = SpawnRetargeted(World, "engine://test_retarget_pair/turned_avatar");
    test::RunAnimationTick(Shared, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(SameRotation(HipsRotation(World, Plain), PlainAlone));
    CHECK(SameRotation(HipsRotation(World, Turned), TurnedAlone));

    Assets.RegisterMemoryAvatar(
        "engine://test_retarget_pair/unloaded_source_avatar",
        MakeHipsAvatar("engine://test_retarget_pair/unloaded_skeleton", Identity)
    );
    asset::AnimationAssetData WaitingClip = LeanClip;
    WaitingClip.SourceAvatarPath = "engine://test_retarget_pair/unloaded_source_avatar";
    Assets.RegisterMemoryAnimation("engine://test_retarget_pair/anim_LeanWaiting", WaitingClip);
    world::World WaitingWorld;
    anim::AnimationEngine::RegisterComponents(WaitingWorld);
    const world::EntityId Waiting = SpawnRetargeted(WaitingWorld, "engine://test_retarget_pair/plain_avatar");
    WaitingWorld.AddOrReplace<anim::AnimationClipPlayerComponent>(Waiting).ClipAssetPath =
        core::AnimationClipPath("engine://test_retarget_pair/anim_LeanWaiting");
    anim::AnimationEngine WaitingEngine;
    test::RunAnimationTick(WaitingEngine, WaitingWorld, Assets, Jobs, 1.0f / 60.0f);
    CHECK(SameRotation(HipsRotation(WaitingWorld, Waiting), Identity));

    Assets.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A one-shot action goes on to its on_finish state, and ends with a clip that has none", "[anim][agent]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-action-chain";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(
        test::LoadPatchedGraph(
            Engine.GetAnimationEngine().GetAnimationGraphs(),
            Engine.GetVfs(),
            test::BlendSpaceGraph,
            core::Json{{"states", {{"Rolling", {{"on_finish", "GetUpBack"}}}}}}
        )
    );
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    WorldRef.SendRequest(anim::AnimationActionRequest{.Target = WorldRef.MakeRef(Hero), .StateName = "Rolling"_id});
    std::vector<std::string> Played;
    for (i32 Tick = 0; Tick < 600 && (Played.empty() || !Played.back().empty()); ++Tick) {
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        const std::string Action{WorldRef.Get<anim::AnimatorRuntimeComponent>(Hero).ActionStateName.GetText()};
        if (Played.empty() || Played.back() != Action) {
            Played.push_back(Action);
        }
    }
    CHECK(Played == std::vector<std::string>{"Rolling", "GetUpBack", ""});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(WorldRef.Get<anim::AnimatorRuntimeComponent>(Hero).ActiveState == anim::LocomotionAnimationState::Grounded);
}

TEST_CASE("A one-shot action whose clip did not load still ends", "[anim]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = test::InTestGame(test::MakeHeadlessConfig("plana-action-failed-clip"));
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(
        test::LoadPatchedGraph(
            Engine.GetAnimationEngine().GetAnimationGraphs(),
            Engine.GetVfs(),
            test::BlendSpaceGraph,
            core::Json{{"states", {{"Rolling", {{"clip", "engine://test_graph/missing_clip"}}}}}}
        )
    );
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    world::World& World = Engine.GetWorld();
    const world::EntityId Hero = World.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    World.SendRequest(anim::AnimationActionRequest{.Target = World.MakeRef(Hero), .StateName = "Rolling"_id});
    usize Finished = 0;
    for (i32 Tick = 0; Tick < 10; ++Tick) {
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        for (const auto& Notify : World.ReadMessages<anim::AnimationNotifyMessage>()) {
            Finished += Notify.EventName == "StateFinished:Rolling"_id ? 1u : 0u;
        }
    }
    CHECK(Finished == 1u);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Hero).ActionStateName.IsEmpty());
}

TEST_CASE("A state plays clips that were loaded before it; an action the graph does not have is ignored", "[anim]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-action-requests");
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    world::World& World = Engine.GetWorld();
    const world::EntityId Hero = World.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    const auto CountAnimations = [&Engine] {
        return Engine.GetAssetManager().Inspect()["alive_animations"].AsU64().value();
    };
    const u64 LoadedBeforeAnyAction = CountAnimations();

    World.SendRequest(anim::AnimationActionRequest{.Target = World.MakeRef(Hero), .StateName = "Rolling"_id});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Hero).ActionStateName == "Rolling"_id);
    CHECK(CountAnimations() == LoadedBeforeAnyAction);

    World.SendRequest(anim::AnimationActionRequest{.Target = World.MakeRef(Hero), .StateName = "Roling"_id});
    World.SendRequest(
        anim::AnimationUpperBodyActionRequest{.Target = World.MakeRef(Hero), .ActionName = "HitRecol"_id}
    );
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Hero).ActionStateName == "Rolling"_id);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Hero).UpperBodyActionName.IsEmpty());

    World.Get<anim::AnimationGraphPlayerComponent>(Hero).OverrideClipPath =
        core::AnimationClipPath("engine://models/mpfb2_human/mpfb2_human.glb/anim_RunFwd");
    World.SendRequest(anim::AnimationActionRequest{.Target = World.MakeRef(Hero), .StateName = "Roling"_id});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Hero).ActionStateName != "Roling"_id);

    World.Remove<anim::AnimationGraphPlayerComponent>(Hero);
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Hero);
    World.SendRequest(anim::AnimationActionRequest{.Target = World.MakeRef(Hero), .StateName = "Landing"_id});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Hero).ActionStateName != "Landing"_id);
}

namespace {

struct HumanoidShowcase {
    plana::runtime::Runtime Engine;
    plana::world::EntityId Hero;

    HumanoidShowcase() {
        using namespace plana;
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-humanoid-showcase";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
        Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
        Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;
        REQUIRE(Engine.Initialize(Config));
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        Hero = Engine.GetWorld().FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
    }
};

}  // namespace

TEST_CASE("A roll with root motion moves the entity and leaves the hips above it", "[anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Hero = Showcase.Hero;
    const f64 StartZ = WorldRef.Get<world::TransformComponent>(Hero).Position.Z;
    auto* HeroAnimation = WorldRef.TryGet<anim::AnimatorComponent>(Hero);
    REQUIRE(HeroAnimation != nullptr);
    WorldRef.SendRequest(anim::AnimationActionRequest{.Target = WorldRef.MakeRef(Hero), .StateName = "Rolling"_id});
    WorldRef.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).CurrentTimeSec = 0.0f;
    HeroAnimation->UpperBodyWeight = 0.0f;

    REQUIRE(Engine.StepFrames(48) == 48ULL);
    const f64 EndZ = WorldRef.Get<world::TransformComponent>(Hero).Position.Z;
    CHECK(EndZ < StartZ - 1.2);

    const asset::HumanoidAvatarData* HeroAvatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Hero);
    REQUIRE(HeroAvatar != nullptr);
    const i32 HipsIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::Hips);
    REQUIRE(HipsIndex >= 0);
    const auto HeroModelMatrices = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Hero);
    REQUIRE(std::cmp_less(HipsIndex, HeroModelMatrices.size()));
    CHECK(std::abs(HeroModelMatrices[static_cast<usize>(HipsIndex)][3].z) < 0.12f);

    REQUIRE(Engine.StepFrames(36) == 36ULL);
    const auto* HeroRun = WorldRef.TryGet<anim::AnimatorRuntimeComponent>(Hero);
    REQUIRE(HeroRun != nullptr);
    CHECK(HeroRun->ActiveState == anim::LocomotionAnimationState::Grounded);
    CHECK(HeroRun->ActionStateName.IsEmpty());
    REQUIRE(WorldRef.TryGet<anim::AnimationGraphPlayerComponent>(Hero) != nullptr);
    CHECK(WorldRef.Get<anim::AnimationGraphPlayerComponent>(Hero).CustomStateName.IsEmpty());
}

TEST_CASE("An upper body action runs once and can be asked for again", "[anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Hero = Showcase.Hero;
    const auto* HeroAnimation = WorldRef.TryGet<anim::AnimatorComponent>(Hero);
    REQUIRE(HeroAnimation != nullptr);
    const auto HeroUpperBody = [&WorldRef, Hero]() {
        return WorldRef.Get<anim::AnimatorRuntimeComponent>(Hero);
    };
    WorldRef.SendRequest(
        anim::AnimationUpperBodyActionRequest{.Target = WorldRef.MakeRef(Hero), .ActionName = "HitRecoil"_id}
    );
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(HeroUpperBody().TargetUpperBodyAction == "HitRecoil"_id);
    CHECK(HeroUpperBody().UpperBodyTimeSec > 0.01f);
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    CHECK(HeroUpperBody().UpperBodyActionName.IsEmpty());
    CHECK(HeroUpperBody().UpperBodyTimeSec == Catch::Approx(0.0f));
    CHECK(HeroAnimation->UpperBodyAction.IsEmpty());

    WorldRef.SendRequest(
        anim::AnimationUpperBodyActionRequest{.Target = WorldRef.MakeRef(Hero), .ActionName = "HitRecoil"_id}
    );
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(HeroUpperBody().UpperBodyActionName == "HitRecoil"_id);
    CHECK(HeroUpperBody().UpperBodyTimeSec > 0.02f);
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    CHECK(HeroUpperBody().UpperBodyActionName.IsEmpty());
}

TEST_CASE("A saved humanoid holds its settings, an inspected one also its runtime values", "[anim][agent]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Hero = Showcase.Hero;
    const core::Json SavedHero = WorldRef.SerializeEntity(Hero, core::FieldFilter::Saved);
    REQUIRE(SavedHero.Contains("components"));
    REQUIRE(SavedHero["components"].Contains("AnimationGraphPlayer"));
    CHECK(SavedHero["components"]["AnimationGraphPlayer"].Contains("graph"));

    const core::Json InspectedHero = WorldRef.SerializeEntity(Hero, core::FieldFilter::All);
    CHECK(InspectedHero["components"]["FootPlacementRuntime"].Contains("active"));
    CHECK(InspectedHero["components"]["FootPlacementRuntime"].Contains("left_foot_ground_model_m"));
    CHECK_FALSE(SavedHero["components"].Contains("FootPlacementRuntime"));

    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const core::Json EntityInspect = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 10},
        {"method", "entity_inspect"},
        {"params", {{"uuid", test::UuidOfNamed(Engine.GetWorld(), "VrmHeroine")}}},
    });
    REQUIRE(EntityInspect.Contains("result"));
    CHECK(EntityInspect["result"].Contains("physics"));
    const core::Json& AnimationEntityInspect = EntityInspect["result"]["anim"];
    CHECK(AnimationEntityInspect["active_state"] == "Grounded");
    CHECK(AnimationEntityInspect.Contains("blend_space_2d"));
    CHECK(AnimationEntityInspect.Contains("avatar"));
    CHECK(AnimationEntityInspect.Contains("retarget_bindings"));
    CHECK(AnimationEntityInspect.Contains("active_morphs"));
    CHECK(AnimationEntityInspect.Contains("ik_state"));
}

TEST_CASE(
    "A ragdoll keeps the face expression, and the agent changes its mass within limits",
    "[anim][agent][tuning]"
) {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Hero = Showcase.Hero;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    auto* HeroExpression = WorldRef.TryGet<anim::ExpressionComponent>(Hero);
    const auto* HeroRagdoll = WorldRef.TryGet<physics::RagdollComponent>(Hero);
    REQUIRE(HeroExpression != nullptr);
    REQUIRE(HeroRagdoll != nullptr);
    HeroExpression->HappyWeight = 0.85f;
    HeroExpression->AutoBlinkEnabled = true;
    HeroExpression->BlinkIntervalSec = 0.50f;
    HeroExpression->BlinkDurationSec = 0.20f;
    WorldRef.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).BlinkTimerSec = 0.02f;
    WorldRef.SendRequest(
        physics::RagdollActivateRequest{.Target = WorldRef.MakeRef(Hero), .ImpulseNs = core::Vec3{40.0f, 30.0f, 90.0f}}
    );
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    REQUIRE(WorldRef.Get<physics::RagdollRuntimeComponent>(Hero).IsPhysicsActive());
    const auto RagdollMorphs = plana::anim::FindActiveMorphWeights(Engine.GetWorld(), Hero);
    CHECK_FALSE(RagdollMorphs.empty());
    CHECK_FALSE(plana::anim::FindPreviousMorphWeights(Engine.GetWorld(), Hero).empty());

    const auto PatchHeroRagdoll = [&](f32 TotalMassKg) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 2},
            {"method", "entity_patch"},
            {"params",
             {{"uuid", WorldRef.GetUuid(Hero).ToString()},
              {"components", {{"Ragdoll", {{"total_mass_kg", TotalMassKg}}}}}}},
        });
    };
    CHECK(PatchHeroRagdoll(-20.0f).Contains("error"));
    REQUIRE(PatchHeroRagdoll(84.0f).Contains("result"));
    CHECK(WorldRef.Get<physics::RagdollComponent>(Hero).TotalMassKg == Catch::Approx(84.0f));
}

TEST_CASE("A clip that turns the hips turns the entity instead, also under a scaled armature root", "[anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    world::World& WorldRef = Engine.GetWorld();
    asset::SkeletonAssetData ScaledRootSkeleton{};
    ScaledRootSkeleton.RootJointIndex = 0u;
    ScaledRootSkeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "ArmatureRoot",
            .ParentIndex = -1,
            .BindRotation = glm::angleAxis(glm::radians(-90.0f), core::Vec3{1.0f, 0.0f, 0.0f}),
            .BindScale = core::Vec3{0.01f, 0.01f, 0.01f},
        }
    );
    ScaledRootSkeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "Pelvis",
            .ParentIndex = 0,
            .BindTranslation = core::Vec3{0.0f, 0.0f, 94.0f},
            .BindRotation = glm::angleAxis(glm::radians(90.0f), core::Vec3{1.0f, 0.0f, 0.0f}),
        }
    );
    Engine.GetAssetManager().RegisterMemorySkeleton("engine://test_scaled_rig/skeleton", ScaledRootSkeleton);

    asset::HumanoidAvatarData ScaledAvatar{};
    ScaledAvatar.SkeletonLogicalPath = "engine://test_scaled_rig/skeleton";
    ScaledAvatar.ReferenceHipsHeightM = 0.94f;
    {
        asset::HumanoidBoneMapping HipsMap{};
        HipsMap.JointName = "Pelvis";
        HipsMap.JointIndex = 1;
        HipsMap.BindModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        HipsMap.TPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        ScaledAvatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)] = std::move(HipsMap);
    }
    Engine.GetAssetManager().RegisterMemoryAvatar("engine://test_scaled_rig/avatar", ScaledAvatar);

    asset::AnimationAssetData TurnClip{};
    TurnClip.ClipName = "Turn90";
    TurnClip.DurationSec = 1.0f;
    TurnClip.KeyframeTimes = {0.0f, 1.0f};
    const core::Quat StartLocalRotation = glm::angleAxis(glm::radians(90.0f), core::Vec3{1.0f, 0.0f, 0.0f});
    const core::Quat EndLocalRotation =
        glm::normalize(StartLocalRotation * glm::angleAxis(glm::half_pi<f32>(), core::Vec3{0.0f, 1.0f, 0.0f}));
    TurnClip.KeyframeValues = {
        StartLocalRotation.x,
        StartLocalRotation.y,
        StartLocalRotation.z,
        StartLocalRotation.w,
        EndLocalRotation.x,
        EndLocalRotation.y,
        EndLocalRotation.z,
        EndLocalRotation.w,
    };
    {
        asset::AnimationChannelBinaryDescription RotationChannel{};
        RotationChannel.TargetJointIndex = 1u;
        RotationChannel.TargetProperty = asset::AnimationTargetProperty::Rotation;
        RotationChannel.Interpolation = asset::AnimationInterpolation::Linear;
        RotationChannel.FirstTimeIndex = 0u;
        RotationChannel.FirstValueIndex = 0u;
        RotationChannel.SampleCount = 2u;
        TurnClip.Channels.push_back(RotationChannel);
    }
    Engine.GetAssetManager().RegisterMemoryAnimation("engine://test_scaled_rig/anim_Turn90", TurnClip);

    const world::EntityId TurnEntity = WorldRef.Spawn("ScaledRootTurnEntity");
    WorldRef.AddOrReplace<world::TransformComponent>(TurnEntity);
    WorldRef.AddOrReplace<world::MeshComponent>(TurnEntity);
    auto& TurnSkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(TurnEntity);
    TurnSkeleton.SkeletonAssetPath = core::SkeletonPath("engine://test_scaled_rig/skeleton");
    TurnSkeleton.AvatarAssetPath = core::AvatarPath("engine://test_scaled_rig/avatar");
    WorldRef.AddOrReplace<anim::AnimatorComponent>(TurnEntity);
    WorldRef.AddOrReplace<anim::AnimationClipPlayerComponent>(
        TurnEntity,
        anim::AnimationClipPlayerComponent{
            .ClipAssetPath = core::AnimationClipPath("engine://test_scaled_rig/anim_Turn90"),
            .Looping = false,
            .ExtractRootMotion = true,
        }
    );
    REQUIRE(Engine.StepFrames(62) == 62ULL);
    const core::Vec3 TurnForward = WorldRef.Get<world::TransformComponent>(TurnEntity).Rotation * core::Axis::Forward;
    CHECK(TurnForward.x == Catch::Approx(-1.0f).margin(0.05f));
    CHECK(std::abs(TurnForward.z) < 0.08f);
    const auto TurnModelMatrices = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), TurnEntity);
    REQUIRE(TurnModelMatrices.size() == 2u);
    CHECK(TurnModelMatrices[1][3].y == Catch::Approx(0.94f).margin(0.02f));
    // The entity turned, so the hips no longer turn inside it.
    const core::Quat HipsRotation = core::ExtractRotation(TurnModelMatrices[1]);
    const core::Quat UnturnedHips = core::ExtractRotation(TurnModelMatrices[0]) * StartLocalRotation;
    CHECK(std::abs(glm::dot(HipsRotation, UnturnedHips)) == Catch::Approx(1.0f).margin(1e-3f));

    WorldRef.Remove<anim::AnimationClipPlayerComponent>(TurnEntity);
    WorldRef.AddOrReplace<anim::AnimationGraphPlayerComponent>(TurnEntity);
    {
        const test::ScopedTestSystem PinPelvis(
            Engine,
            {
                .Name = "test.pin_pelvis",
                .Stage = world::SystemStage::PostPhysics,
                .After = {"gameplay.humanoid_post_physics"},
                .Writes = world::Access<anim::FootPlacementRuntimeComponent>(),
                .Run = [&](world::SystemContext&) {
                    if (auto* TurnFoot =
                            WorldRef.TryGet<anim::FootPlacementRuntimeComponent>(gameplay::GameplayWrite, TurnEntity)) {
                        TurnFoot->PelvisHeightOffsetM = -0.20f;
                    }
                },
            }
        );
        REQUIRE(Engine.StepFrames(2) == 2ULL);
    }
    CHECK(anim::FindModelSpaceMatrices(WorldRef, TurnEntity)[1][3].y == Catch::Approx(0.74f).margin(0.02f));
    REQUIRE(WorldRef.IsAlive(TurnEntity));
    WorldRef.Despawn(TurnEntity);
}

TEST_CASE("Root motion walks in the direction the clip turned to, and starts over for a new avatar", "[anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    world::World& WorldRef = Engine.GetWorld();
    asset::SkeletonAssetData TurnWalkSkeleton{};
    TurnWalkSkeleton.RootJointIndex = 0u;
    TurnWalkSkeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "Hips",
            .ParentIndex = -1,
            .BindTranslation = core::Vec3{0.0f, 0.94f, 0.0f},
        }
    );
    Engine.GetAssetManager().RegisterMemorySkeleton("engine://test_turn_walk_rig/skeleton", TurnWalkSkeleton);

    asset::HumanoidAvatarData TurnWalkAvatar{};
    TurnWalkAvatar.SkeletonLogicalPath = "engine://test_turn_walk_rig/skeleton";
    TurnWalkAvatar.ReferenceHipsHeightM = 0.94f;
    {
        asset::HumanoidBoneMapping HipsMap{};
        HipsMap.JointName = "Hips";
        HipsMap.JointIndex = 0;
        HipsMap.BindModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        HipsMap.TPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        TurnWalkAvatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)] = std::move(HipsMap);
    }
    Engine.GetAssetManager().RegisterMemoryAvatar("engine://test_turn_walk_rig/avatar", TurnWalkAvatar);

    const core::Quat Yaw0{1.0f, 0.0f, 0.0f, 0.0f};
    const core::Quat Yaw90 = glm::angleAxis(glm::half_pi<f32>(), core::Vec3{0.0f, 1.0f, 0.0f});
    asset::AnimationAssetData TurnWalkClip{};
    TurnWalkClip.ClipName = "TurnThenWalk";
    TurnWalkClip.DurationSec = 1.0f;
    TurnWalkClip.KeyframeTimes = {0.0f, 0.5f, 1.0f};
    TurnWalkClip.KeyframeValues = {
        Yaw0.x,  Yaw0.y, Yaw0.z, Yaw0.w, Yaw90.x, Yaw90.y, Yaw90.z, Yaw90.w, Yaw90.x, Yaw90.y, Yaw90.z,
        Yaw90.w, 0.0f,   0.94f,  0.0f,   0.0f,    0.94f,   0.0f,    -1.0f,   0.94f,   0.0f,
    };
    {
        asset::AnimationChannelBinaryDescription RotationChannel{};
        RotationChannel.TargetJointIndex = 0u;
        RotationChannel.TargetProperty = asset::AnimationTargetProperty::Rotation;
        RotationChannel.Interpolation = asset::AnimationInterpolation::Linear;
        RotationChannel.FirstTimeIndex = 0u;
        RotationChannel.FirstValueIndex = 0u;
        RotationChannel.SampleCount = 3u;
        TurnWalkClip.Channels.push_back(RotationChannel);

        asset::AnimationChannelBinaryDescription PositionChannel{};
        PositionChannel.TargetJointIndex = 0u;
        PositionChannel.TargetProperty = asset::AnimationTargetProperty::Translation;
        PositionChannel.Interpolation = asset::AnimationInterpolation::Linear;
        PositionChannel.FirstTimeIndex = 0u;
        PositionChannel.FirstValueIndex = 12u;
        PositionChannel.SampleCount = 3u;
        TurnWalkClip.Channels.push_back(PositionChannel);
    }
    Engine.GetAssetManager().RegisterMemoryAnimation("engine://test_turn_walk_rig/anim_TurnThenWalk", TurnWalkClip);

    const core::WorldPosition64 StartPosition{30.0, 0.0, 30.0};
    const world::EntityId WalkEntity = WorldRef.Spawn("TurnThenWalkEntity");
    WorldRef.AddOrReplace<world::TransformComponent>(WalkEntity, world::TransformComponent{.Position = StartPosition});
    WorldRef.AddOrReplace<world::MeshComponent>(WalkEntity);
    auto& WalkSkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(WalkEntity);
    WalkSkeleton.SkeletonAssetPath = core::SkeletonPath("engine://test_turn_walk_rig/skeleton");
    WalkSkeleton.AvatarAssetPath = core::AvatarPath("engine://test_turn_walk_rig/avatar");
    WorldRef.AddOrReplace<anim::AnimatorComponent>(WalkEntity);
    WorldRef.AddOrReplace<anim::AnimationClipPlayerComponent>(
        WalkEntity,
        anim::AnimationClipPlayerComponent{
            .ClipAssetPath = core::AnimationClipPath("engine://test_turn_walk_rig/anim_TurnThenWalk"),
            .Looping = false,
            .ExtractRootMotion = true,
        }
    );

    REQUIRE(Engine.StepFrames(75) == 75ULL);
    const auto* WalkTransform = WorldRef.TryGet<world::TransformComponent>(WalkEntity);
    REQUIRE(WalkTransform != nullptr);
    const core::Vec3 WalkForward = WalkTransform->Rotation * core::Axis::Forward;
    CHECK(WalkForward.x == Catch::Approx(-1.0f).margin(0.05f));
    const core::DVec3 Moved = WalkTransform->Position.OffsetFrom(StartPosition);
    CHECK(Moved.x == Catch::Approx(-1.0).margin(0.06));
    CHECK(std::abs(Moved.z) < 0.06);

    asset::HumanoidAvatarData TurnedAvatar = TurnWalkAvatar;
    {
        auto& HipsMap = TurnedAvatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)];
        HipsMap.BindModelRotation = Yaw90;
        HipsMap.TPoseModelRotation = Yaw90;
    }
    Engine.GetAssetManager().RegisterMemoryAvatar("engine://test_turn_walk_rig/avatar_turned", TurnedAvatar);

    auto* SwapSkeleton = WorldRef.TryGet<anim::SkinnedMeshComponent>(WalkEntity);
    auto* SwapAnimation = WorldRef.TryGet<anim::AnimatorComponent>(WalkEntity);
    REQUIRE(SwapSkeleton != nullptr);
    REQUIRE(SwapAnimation != nullptr);
    SwapSkeleton->AvatarAssetPath = core::AvatarPath("engine://test_turn_walk_rig/avatar_turned");
    WorldRef.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, WalkEntity).CurrentTimeSec = 0.0f;
    const core::WorldPosition64 SwapStartPosition = WalkTransform->Position;

    REQUIRE(Engine.StepFrames(75) == 75ULL);
    const auto* SwapTransform = WorldRef.TryGet<world::TransformComponent>(WalkEntity);
    REQUIRE(SwapTransform != nullptr);
    const core::Vec3 SwapForward = SwapTransform->Rotation * core::Axis::Forward;
    CHECK(SwapForward.z == Catch::Approx(1.0f).margin(0.05f));
    const core::DVec3 SwapMoved = SwapTransform->Position.OffsetFrom(SwapStartPosition);
    CHECK(SwapMoved.z == Catch::Approx(1.0).margin(0.06));
    CHECK(std::abs(SwapMoved.x) < 0.06);
    REQUIRE(WorldRef.IsAlive(WalkEntity));
    WorldRef.Despawn(WalkEntity);
}

TEST_CASE("World resources list no ragdoll or animation graph", "[anim][agent]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const core::Json AllResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "world_query"},
        {"params", {{"include_resources", true}, {"limit", 0}}},
    });
    REQUIRE(AllResponse.Contains("result"));
    CHECK_FALSE(AllResponse["result"]["resources"].Contains("ragdoll"));
    CHECK_FALSE(AllResponse["result"]["resources"].Contains("animation_graph"));
}

TEST_CASE("A loaded animation graph can be patched while it plays", "[anim][tuning]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    HumanoidShowcase Showcase;
    runtime::Runtime& Engine = Showcase.Engine;
    const anim::AnimationGraphLibrary& LoadedGraphs = Engine.GetAnimationEngine().GetAnimationGraphs();
    CHECK(LoadedGraphs.Contains(test::BlendSpaceGraph));
    REQUIRE(
        test::LoadPatchedGraph(
            Engine.GetAnimationEngine().GetAnimationGraphs(),
            Engine.GetVfs(),
            test::BlendSpaceGraph,
            core::Json{{"upper_body_layers", {{"Wave", {{"chest_feather", 0.95f}}}}}}
        )
    );
    CHECK(
        Engine.GetAnimationEngine()
            .GetAnimationGraphs()
            .GetOrLoad(test::BlendSpaceGraph)
            ->UpperBodyLayers.at("Wave"_id)
            .ChestFeatherWeight == Catch::Approx(0.95f)
    );
    REQUIRE(Engine.StepFrames(2) == 2ULL);
}

TEST_CASE(
    "Animation carried state lives in AnimatorRuntimeComponent: dropping the system caches keeps the pose",
    "[anim][ecs]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const auto MakeConfig = [](const char* Name) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = Name;
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
        Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
        Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
        Config.DeterministicClock = true;
        Config.WorkerThreads = 1;
        return Config;
    };

    runtime::Runtime Reference;
    runtime::Runtime Rebuilt;
    REQUIRE(Reference.Initialize(MakeConfig("plana-anim-carried-reference")));
    REQUIRE(Rebuilt.Initialize(MakeConfig("plana-anim-carried-rebuilt")));

    const auto StartRoll = [](runtime::Runtime& Engine) {
        world::World& WorldRef = Engine.GetWorld();
        const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        WorldRef.SendRequest(anim::AnimationActionRequest{.Target = WorldRef.MakeRef(Hero), .StateName = "Rolling"_id});
        WorldRef.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).CurrentTimeSec = 0.0f;
    };

    REQUIRE(Reference.StepFrames(12) == 12ULL);
    REQUIRE(Rebuilt.StepFrames(12) == 12ULL);
    StartRoll(Reference);
    StartRoll(Rebuilt);
    REQUIRE(Reference.StepFrames(5) == 5ULL);
    REQUIRE(Rebuilt.StepFrames(5) == 5ULL);

    world::World& RebuiltWorld = Rebuilt.GetWorld();
    const world::EntityId RebuiltHero = RebuiltWorld.FindEntityByName("VrmHeroine");
    const auto* Carried = RebuiltWorld.TryGet<anim::AnimatorRuntimeComponent>(RebuiltHero);
    REQUIRE(Carried != nullptr);
    CHECK(Carried->StateInitialized);
    const auto* Shown = RebuiltWorld.TryGet<anim::SkinnedMeshRuntimeComponent>(RebuiltHero);
    REQUIRE(Shown != nullptr);
    CHECK_FALSE(Shown->LocalPoses.empty());

    CHECK(RebuiltWorld.SerializeEntity(RebuiltHero, core::FieldFilter::All)["components"].Contains("AnimatorRuntime"));
    CHECK_FALSE(
        RebuiltWorld.SerializeEntity(RebuiltHero, core::FieldFilter::Saved)["components"].Contains("AnimatorRuntime")
    );

    Rebuilt.GetAnimationEngine().DropSharedCaches();
    plana::anim::AnimationEngine::ForgetEntityCaches(
        plana::anim::AnimationCacheWorld(RebuiltWorld, plana::anim::AnimationWrite)
    );

    REQUIRE(Reference.StepFrames(20) == 20ULL);
    REQUIRE(Rebuilt.StepFrames(20) == 20ULL);

    const world::EntityId ReferenceHero = Reference.GetWorld().FindEntityByName("VrmHeroine");
    const auto ReferenceMatrices = plana::anim::FindModelSpaceMatrices(Reference.GetWorld(), ReferenceHero);
    const auto RebuiltMatrices = plana::anim::FindModelSpaceMatrices(Rebuilt.GetWorld(), RebuiltHero);
    REQUIRE_FALSE(ReferenceMatrices.empty());
    REQUIRE(ReferenceMatrices.size() == RebuiltMatrices.size());
    f32 MaxDiff = 0.0f;
    for (usize Joint = 0; Joint < ReferenceMatrices.size(); ++Joint) {
        for (plana::i32 Column = 0; Column < 4; ++Column) {
            for (plana::i32 Row = 0; Row < 4; ++Row) {
                MaxDiff = std::max(
                    MaxDiff,
                    std::abs(ReferenceMatrices[Joint][Column][Row] - RebuiltMatrices[Joint][Column][Row])
                );
            }
        }
    }
    CHECK(MaxDiff < 1.0e-4f);
    CHECK(
        Reference.GetWorld().Get<world::TransformComponent>(ReferenceHero).Position.Z ==
        Catch::Approx(RebuiltWorld.Get<world::TransformComponent>(RebuiltHero).Position.Z).margin(1.0e-6)
    );

    Rebuilt.Shutdown();
    Reference.Shutdown();
}

TEST_CASE(
    "A clip retargeted onto an MMD skeleton keeps its legs; the rig's own clip still solves IK",
    "[anim][retarget][ik]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const auto Joint = [](const char* Name, i32 Parent, core::Vec3 Offset) {
        return asset::SkeletonJointDescription{.Name = Name, .ParentIndex = Parent, .BindTranslation = Offset};
    };
    // Source: hips, thigh, shin, foot. Target: the same leg under an MMD root, with a leg IK bone (child of the root,
    // at the ankle) whose chain bends the knee and turns the thigh.
    asset::SkeletonAssetData Source{};
    Source.ContentHash = core::Uuid{11u, 11u};
    Source.Joints = {
        Joint("hips", -1, {0.0f, 0.9f, 0.0f}),
        Joint("thigh", 0, {0.1f, 0.0f, 0.0f}),
        Joint("shin", 1, {0.0f, -0.45f, 0.0f}),
        Joint("foot", 2, {0.0f, -0.40f, 0.0f}),
    };
    asset::SkeletonAssetData Target{};
    Target.ContentHash = core::Uuid{12u, 12u};
    Target.Joints = {
        Joint("root", -1, {0.0f, 0.0f, 0.0f}),
        Joint("hips", 0, {0.0f, 0.9f, 0.0f}),
        Joint("thigh", 1, {0.1f, 0.0f, 0.0f}),
        Joint("shin", 2, {0.0f, -0.45f, 0.0f}),
        Joint("foot", 3, {0.0f, -0.40f, 0.0f}),
        Joint("leg_ik", 0, {0.1f, 0.05f, 0.0f}),
    };
    constexpr u32 TargetThigh = 2u;
    asset::MmdRigData& Rig = Target.MmdRig;
    Rig.EvaluationOrder = {0u, 1u, 2u, 3u, 4u, 5u};
    Rig.IkChains.push_back(
        asset::MmdIkChainDescription{
            .IkJoint = 5u,
            .EffectorJoint = 4u,
            .LoopCount = 40u,
            .LimitAngle = 1.0f,
            .Links = {
                asset::MmdIkLinkDescription{
                    .Joint = 3u,
                    .HasLimit = true,
                    .LimitMin = {0.0087f, 0.0f, 0.0f},
                    .LimitMax = {std::numbers::pi_v<f32>, 0.0f, 0.0f},
                },
                asset::MmdIkLinkDescription{.Joint = TargetThigh},
            },
        }
    );

    const char* SourceSkeletonPath = "engine://test_mmd_retarget/source_skeleton";
    const char* TargetSkeletonPath = "engine://test_mmd_retarget/target_skeleton";
    Assets.RegisterMemorySkeleton(SourceSkeletonPath, Source);
    Assets.RegisterMemorySkeleton(TargetSkeletonPath, Target);
    const auto MakeAvatar = [](const char* SkeletonPath, const asset::SkeletonAssetData& Skeleton, i32 Hips) {
        asset::HumanoidAvatarData Avatar{};
        Avatar.SkeletonLogicalPath = SkeletonPath;
        Avatar.ReferenceHipsHeightM = 0.9f;
        const std::array<asset::HumanoidBoneId, 4> Bones{
            asset::HumanoidBoneId::Hips,
            asset::HumanoidBoneId::LeftUpperLeg,
            asset::HumanoidBoneId::LeftLowerLeg,
            asset::HumanoidBoneId::LeftFoot,
        };
        for (usize Index = 0; Index < Bones.size(); ++Index) {
            asset::HumanoidBoneMapping& Bone = Avatar.Bones[static_cast<usize>(Bones[Index])];
            Bone.JointIndex = Hips + static_cast<i32>(Index);
            Bone.JointName = Skeleton.Joints[static_cast<usize>(Bone.JointIndex)].Name;
        }
        return Avatar;
    };
    Assets.RegisterMemoryAvatar("engine://test_mmd_retarget/source_avatar", MakeAvatar(SourceSkeletonPath, Source, 0));
    Assets.RegisterMemoryAvatar("engine://test_mmd_retarget/target_avatar", MakeAvatar(TargetSkeletonPath, Target, 1));

    const core::Quat Kick = glm::angleAxis(-0.6f, core::Vec3{1.0f, 0.0f, 0.0f});
    const auto MakeKickClip = [&Kick](u32 ThighJoint, std::string SourceAvatarPath) {
        asset::AnimationAssetData Clip{};
        Clip.ClipName = "Kick";
        Clip.SourceAvatarPath = std::move(SourceAvatarPath);
        Clip.DurationSec = 1.0f;
        Clip.KeyframeTimes = {0.0f, 1.0f};
        Clip.KeyframeValues = {Kick.x, Kick.y, Kick.z, Kick.w, Kick.x, Kick.y, Kick.z, Kick.w};
        Clip.Channels.push_back(
            asset::AnimationChannelBinaryDescription{
                .TargetJointIndex = ThighJoint,
                .TargetProperty = asset::AnimationTargetProperty::Rotation,
                .Interpolation = asset::AnimationInterpolation::Linear,
                .SampleCount = 2u,
                .FirstTimeIndex = 0u,
                .FirstValueIndex = 0u,
            }
        );
        return Clip;
    };
    Assets.RegisterMemoryAnimation(
        "engine://test_mmd_retarget/anim_Retargeted",
        MakeKickClip(1u, "engine://test_mmd_retarget/source_avatar")
    );
    Assets.RegisterMemoryAnimation("engine://test_mmd_retarget/anim_Own", MakeKickClip(TargetThigh, {}));

    asset::AnimationAssetData IkOffClip = MakeKickClip(TargetThigh, {});
    IkOffClip.KeyframeValues.push_back(0.0f);
    IkOffClip.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = Rig.IkChains[0].IkJoint,
            .TargetProperty = asset::AnimationTargetProperty::IkEnabled,
            .Interpolation = asset::AnimationInterpolation::Step,
            .SampleCount = 1u,
            .FirstTimeIndex = 0u,
            .FirstValueIndex = 8u,
            .ValueArity = 1u,
        }
    );
    Assets.RegisterMemoryAnimation("engine://test_mmd_retarget/anim_IkOff", std::move(IkOffClip));

    enum class Player : u8 { Clip, GraphState };
    const auto ThighRotationPlaying = [&](const char* ClipPath, Player Through, core::StringId UpperBodyAction) {
        anim::AnimationEngine Engine;
        Engine.GetAnimationGraphs().SetFileSystem(&Vfs);
        world::World World;
        anim::AnimationEngine::RegisterComponents(World);
        const world::EntityId Entity = World.Spawn("MmdLeg");
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
        Mesh.SkeletonAssetPath = core::SkeletonPath(core::PathText{TargetSkeletonPath});
        Mesh.AvatarAssetPath = core::AvatarPath("engine://test_mmd_retarget/target_avatar");
        World.AddOrReplace<anim::AnimatorComponent>(Entity).UpperBodyAction = UpperBodyAction;
        const core::AnimationClipPath Clip(core::PathText{ClipPath});
        if (Through == Player::Clip) {
            World.AddOrReplace<anim::AnimationClipPlayerComponent>(Entity).ClipAssetPath = Clip;
        } else {
            auto& GraphPlayer = World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity);
            GraphPlayer.Graph = core::AnimationGraphPath(test::BlendSpaceGraph);
            GraphPlayer.CustomStateName = "Kick"_id;
            GraphPlayer.OverrideClipPath = Clip;
        }
        for (i32 Tick = 0; Tick < 30; ++Tick) {
            test::RunAnimationTick(Engine, World, Assets, Jobs, 1.0f / 60.0f);
        }
        const auto Matrices = plana::anim::FindModelSpaceMatrices(World, Entity);
        REQUIRE(Matrices.size() == Target.Joints.size());
        return glm::quat_cast(Matrices[TargetThigh]);
    };
    const auto SameRotation = [](const core::Quat& A, const core::Quat& B) {
        return std::abs(glm::dot(A, B)) > 0.99999f;
    };

    const char* Retargeted = "engine://test_mmd_retarget/anim_Retargeted";
    const char* Own = "engine://test_mmd_retarget/anim_Own";
    const char* IkOff = "engine://test_mmd_retarget/anim_IkOff";
    for (const Player Through : {Player::Clip, Player::GraphState}) {
        CAPTURE(Through == Player::GraphState);
        CHECK(SameRotation(ThighRotationPlaying(Retargeted, Through, {}), Kick));
        // The rig's own clip (a VMD) leaves its IK chain on, as MMD does: the leg goes back to the IK bone.
        CHECK_FALSE(SameRotation(ThighRotationPlaying(Own, Through, {}), Kick));
        CHECK(SameRotation(ThighRotationPlaying(IkOff, Through, {}), Kick));
        const core::StringId RetargetedArms = core::StringId::FromText(Retargeted);
        CHECK_FALSE(SameRotation(ThighRotationPlaying(Own, Through, RetargetedArms), Kick));
    }

    Assets.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A clip whose source avatar cannot be found is not played by joint index", "[anim][retarget]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    constexpr std::string_view SkeletonPath = "engine://test_missing_source/target_skeleton";
    constexpr std::string_view ClipPath = "engine://test_missing_source/anim_Lean";
    asset::SkeletonAssetData Skeleton{};
    Skeleton.ContentHash = core::Uuid{9u, 9u};
    Skeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "Hips",
            .ParentIndex = -1,
            .BindTranslation = core::Vec3{0.0f, 0.94f, 0.0f},
        }
    );
    Assets.RegisterMemorySkeleton(SkeletonPath, std::move(Skeleton));

    const core::Quat Lean = glm::angleAxis(0.6f, core::Vec3{1.0f, 0.0f, 0.0f});
    asset::AnimationAssetData Clip{};
    Clip.ClipName = "Lean";
    Clip.SourceAvatarPath = "engine://test_missing_source/no_such_model/avatar";
    Clip.DurationSec = 1.0f;
    Clip.KeyframeTimes = {0.0f, 1.0f};
    Clip.KeyframeValues = {Lean.x, Lean.y, Lean.z, Lean.w, Lean.x, Lean.y, Lean.z, Lean.w};
    Clip.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = 0u,
            .TargetProperty = asset::AnimationTargetProperty::Rotation,
            .Interpolation = asset::AnimationInterpolation::Linear,
            .SampleCount = 2u,
            .FirstTimeIndex = 0u,
            .FirstValueIndex = 0u,
        }
    );
    Assets.RegisterMemoryAnimation(ClipPath, std::move(Clip));

    anim::AnimationEngine Animation;
    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Entity = World.Spawn("Target");
    World.AddOrReplace<world::TransformComponent>(Entity);
    World.AddOrReplace<world::MeshComponent>(Entity);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Entity).SkeletonAssetPath =
        core::SkeletonPath(core::PathText{SkeletonPath});
    World.AddOrReplace<anim::AnimatorComponent>(Entity);
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Entity).ClipAssetPath =
        core::AnimationClipPath(core::PathText{ClipPath});
    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);

    const auto Matrices = plana::anim::FindModelSpaceMatrices(World, Entity);
    REQUIRE(Matrices.size() == 1u);
    const core::Quat Shown = glm::quat_cast(Matrices[0]);
    CHECK(std::abs(glm::dot(Shown, core::Quat{1.0f, 0.0f, 0.0f, 0.0f})) > 0.99999f);

    Assets.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("An action asked for in the air plays there; one begun on the ground ends with the ground", "[anim]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-air-action");
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    world::World& World = Engine.GetWorld();
    const world::EntityId Hero = World.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    const auto Run = [&World, Hero]() -> const anim::AnimatorRuntimeComponent& {
        return World.Get<anim::AnimatorRuntimeComponent>(Hero);
    };
    const auto SendRoll = [&World, Hero] {
        World.SendRequest(anim::AnimationActionRequest{.Target = World.MakeRef(Hero), .StateName = "Rolling"_id});
    };

    SendRoll();
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    REQUIRE(Run().ActionStateName == "Rolling"_id);
    core::WorldPosition64 Above = World.Get<world::TransformComponent>(Hero).Position;
    Above.Y += 40.0;
    World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Hero), .Position = Above});
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(Run().ActiveState == anim::LocomotionAnimationState::Jumping);
    CHECK(Run().ActionStateName.IsEmpty());

    SendRoll();
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    CHECK(Run().ActionStateName == "Rolling"_id);
    CHECK(Run().ActionInAir);
}

TEST_CASE("A BoneSocket whose name the parent's skeleton lacks says so once", "[anim]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-bone-socket-name");
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    const world::EntityId Hero = World.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    const world::EntityId Sword = World.Spawn("Sword");
    World.AddOrReplace<world::TransformComponent>(Sword);
    World.AddOrReplace<world::ChildOfComponent>(Sword, world::ChildOfComponent{.Parent = World.MakeRef(Hero)});
    World.AddOrReplace<world::BoneSocketComponent>(Sword).SocketName = "RigthHandSocket"_id;
    REQUIRE(Engine.StepFrames(6) == 6ULL);

    const core::LogHistoryReadResult Logs = Engine.GetLogHistory().Read(0, core::LogLevel::Warn, 256);
    CHECK(std::ranges::count_if(Logs.Entries, [](const core::LogHistoryEntry& Entry) {
              return Entry.Message.contains("RigthHandSocket");
          }) == 1);
    CHECK_FALSE(World.Get<world::BoneSocketRuntimeComponent>(Sword).Found);
}
