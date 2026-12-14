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
#include "CharacterWriteKey.h"
#include "TestAgentTools.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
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
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("2D BlendSpace weights, cross-rig A-pose retargeting, upper-body masks, & notifies", "[anim][retarget]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    anim::AnimationEngine AnimationEngine;
    AnimationEngine.GetAnimationGraphs().SetFileSystem(&Vfs);
    const std::shared_ptr<const anim::AnimationGraph> Graph =
        AnimationEngine.GetAnimationGraphs().Get(test::BlendSpaceGraph);
    REQUIRE(Graph != nullptr);
    REQUIRE(Graph->LocomotionSamples2D.size() >= 6u);

    // 1. Verify 2D Gradient Band Interpolation partition-of-unity & exact sample reproduction.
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

    // 2. Cross-skeleton retargeting: VRoid heroine vroid_sample_a (T-pose) retargeting MPFB2
    // 53-bone A-pose clips!
    world::World World;
    anim::AnimationEngine::RegisterComponents(World);

    const world::EntityId MpfbEntity = World.Spawn("MpfbRef");
    {
        World.AddOrReplace<world::TransformComponent>(MpfbEntity);
        World.AddOrReplace<world::MeshComponent>(MpfbEntity);
        auto& MpfbMesh = World.AddOrReplace<anim::SkinnedMeshComponent>(MpfbEntity);
        MpfbMesh.SkeletonAssetPath = core::SkeletonPath("engine://models/mpfb2_human/skeleton");
        MpfbMesh.AvatarAssetPath = core::AvatarPath("engine://models/mpfb2_human/avatar");
        World.AddOrReplace<anim::AnimatorComponent>(MpfbEntity);
        World.AddOrReplace<anim::AnimationGraphPlayerComponent>(MpfbEntity).Graph =
            core::AnimationGraphPath(test::BlendSpaceGraph);
    }

    const world::EntityId VroidEntity = World.Spawn("VroidHeroineRetargeted");
    {
        World.AddOrReplace<world::TransformComponent>(VroidEntity);
        World.AddOrReplace<world::MeshComponent>(VroidEntity).MeshAssetPath =
            core::MeshPath("engine://models/vroid_sample_a");
        auto& VroidMesh = World.AddOrReplace<anim::SkinnedMeshComponent>(VroidEntity);
        VroidMesh.SkeletonAssetPath = core::SkeletonPath("engine://models/vroid_sample_a/skeleton");
        VroidMesh.AvatarAssetPath = core::AvatarPath("engine://models/vroid_sample_a/avatar");
        World.AddOrReplace<anim::AnimatorComponent>(VroidEntity);
        World.AddOrReplace<anim::AnimationGraphPlayerComponent>(VroidEntity).Graph =
            core::AnimationGraphPath(test::BlendSpaceGraph);
    }

    auto* VroidAnimation = World.TryGet<anim::AnimatorComponent>(VroidEntity);
    REQUIRE(VroidAnimation != nullptr);

    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);

    const auto MpfbPalette = plana::anim::FindSkinningPalette(World, MpfbEntity);
    const auto VroidPalette = plana::anim::FindSkinningPalette(World, VroidEntity);
    const auto MpfbModel = plana::anim::FindModelSpaceMatrices(World, MpfbEntity);
    const auto VroidModel = plana::anim::FindModelSpaceMatrices(World, VroidEntity);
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

    const asset::HumanoidAvatarData* MpfbAvatar = plana::anim::FindEntityAvatar(World, MpfbEntity);
    const asset::HumanoidAvatarData* VroidAvatar = plana::anim::FindEntityAvatar(World, VroidEntity);
    REQUIRE(MpfbAvatar != nullptr);
    REQUIRE(VroidAvatar != nullptr);

    // Proportional retargeting preserves distinct stature between 1.72m MPFB2 and 1.53m VRoid
    // heroine during Idle.
    const i32 MpfbHead = MpfbAvatar->FindJointIndex(asset::HumanoidBoneId::Head);
    const i32 VroidHead = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::Head);
    REQUIRE(MpfbHead >= 0);
    REQUIRE(VroidHead >= 0);
    const f32 MpfbHeadY = MpfbModel[static_cast<usize>(MpfbHead)][3].y;
    const f32 VroidHeadY = VroidModel[static_cast<usize>(VroidHead)][3].y;
    CHECK(MpfbHeadY > VroidHeadY + 0.12f);

    // T-Pose rotational calibration keeps VRoid heroine's retargeted arm inclination consistent
    // with MPFB2's despite MPFB2's A-pose bind rig vs VRM's T-pose bind rig!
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

    // Finger T-pose calibration keeps retargeted VRoid index finger aligned with forearm/hand
    // rather than hyper-extending ~38 deg backward!
    {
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

    // Verify local-space additive blending exactness on non-identity reference joint rotations:
    // Base == Ref with Weight == 1.0 must reproduce LayerPose exactly!
    {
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

    // 3. Upper-Body Bone Mask ("Wave") & Additive Layer ("HitRecoil") preserve lower-body pose!
    auto& VroidMotion = World.GetOrAdd<anim::LocomotionInputRuntimeComponent>(character::CharacterWrite, VroidEntity);
    VroidMotion.LocalMoveVelocityMps = core::Vec2{0.0f, -2.5f};  // [x, z] character frame: forward -Z
    VroidMotion.LocomotionSpeedMps = 2.5f;
    VroidAnimation->UpperBodyAction.clear();
    VroidAnimation->UpperBodyWeight = 0.0f;
    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 0.10f);

    const i32 RightFootIndex = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
    const i32 RightHandIndex = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightHand);
    const i32 ChestIndex = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::Chest);
    REQUIRE(RightFootIndex >= 0);
    REQUIRE(RightHandIndex >= 0);
    REQUIRE(ChestIndex >= 0);

    const core::Vec3 BaseFootPosition{
        plana::anim::FindModelSpaceMatrices(World, VroidEntity)[static_cast<usize>(RightFootIndex)][3]
    };
    const core::Vec3 BaseHandPosition{
        plana::anim::FindModelSpaceMatrices(World, VroidEntity)[static_cast<usize>(RightHandIndex)][3]
    };
    const core::Quat BaseChestRotation =
        glm::quat_cast(plana::anim::FindModelSpaceMatrices(World, VroidEntity)[static_cast<usize>(ChestIndex)]);

    VroidAnimation->UpperBodyAction = "Wave";
    VroidAnimation->UpperBodyWeight = 1.0f;
    World.TryGet<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, VroidEntity)->UpperBodyTimeSec = 0.25f;
    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 0.0f);

    const core::Vec3 MaskedFootPosition{
        plana::anim::FindModelSpaceMatrices(World, VroidEntity)[static_cast<usize>(RightFootIndex)][3]
    };
    const core::Vec3 MaskedHandPosition{
        plana::anim::FindModelSpaceMatrices(World, VroidEntity)[static_cast<usize>(RightHandIndex)][3]
    };
    CHECK(glm::distance(BaseFootPosition, MaskedFootPosition) < 1e-4f);
    CHECK(glm::distance(BaseHandPosition, MaskedHandPosition) > 0.15f);

    VroidAnimation->UpperBodyAction = "HitRecoil";
    VroidAnimation->UpperBodyWeight = 1.0f;
    World.TryGet<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, VroidEntity)->UpperBodyTimeSec = 0.12f;
    test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 0.0f);

    const core::Vec3 AdditiveFootPosition{
        plana::anim::FindModelSpaceMatrices(World, VroidEntity)[static_cast<usize>(RightFootIndex)][3]
    };
    const core::Quat AdditiveChestRotation =
        glm::quat_cast(plana::anim::FindModelSpaceMatrices(World, VroidEntity)[static_cast<usize>(ChestIndex)]);
    CHECK(glm::distance(BaseFootPosition, AdditiveFootPosition) < 1e-4f);
    CHECK(std::abs(glm::dot(BaseChestRotation, AdditiveChestRotation)) < 0.999f);

    // 4. Deterministic Locomotion Footstep Notifies & a baton on the right hand's BoneSocket.
    const world::EntityId Baton = World.Spawn("TestBaton");
    World.AddOrReplace<world::TransformComponent>(Baton).Position = core::WorldPosition64{0.0, 0.10, 0.0};
    World.AddOrReplace<world::ChildOfComponent>(Baton).Parent =
        World.MakeRef(World.FindEntityByName("VroidHeroineRetargeted"));
    World.AddOrReplace<world::BoneSocketComponent>(Baton).SocketName = "RightHandSocket";
    // A plain child of the baton follows it like any other hierarchy.
    const world::EntityId Tip = World.Spawn("TestBatonTip");
    World.AddOrReplace<world::TransformComponent>(Tip).Position = core::WorldPosition64{0.0, 0.20, 0.0};
    World.AddOrReplace<world::ChildOfComponent>(Tip).Parent = World.MakeRef(Baton);

    bool SawLeftFootstep = false;
    bool SawRightFootstep = false;
    for (plana::i32 Tick = 0; Tick < 90; ++Tick) {
        World.ClearMessages();
        test::RunAnimationTick(AnimationEngine, World, Assets, Jobs, 1.0f / 60.0f);
        for (const anim::AnimationNotifyMessage& Ev : World.ReadMessages<anim::AnimationNotifyMessage>()) {
            if (World.Resolve(Ev.Source) == VroidEntity && Ev.EventName == "FootstepLeft") {
                SawLeftFootstep = true;
            }
            if (World.Resolve(Ev.Source) == VroidEntity && Ev.EventName == "FootstepRight") {
                SawRightFootstep = true;
            }
        }
    }
    CHECK(SawLeftFootstep);
    CHECK(SawRightFootstep);
    // The baton hangs from the hand, well above the ground; its own Transform stays the offset from the socket.
    REQUIRE(World.TryGet<world::BoneSocketRuntimeComponent>(Baton)->Found);
    CHECK(World.TryGet<world::GlobalTransformComponent>(Baton)->Position.Y > 0.60);
    CHECK(World.TryGet<world::TransformComponent>(Baton)->Position.Y == 0.10);
    const auto* BatonGlobal = World.TryGet<world::GlobalTransformComponent>(Baton);
    const core::Vec3 TipOffset{
        World.TryGet<world::GlobalTransformComponent>(Tip)->Position.OffsetFrom(BatonGlobal->Position)
    };
    CHECK(
        glm::distance(TipOffset, BatonGlobal->Rotation * (BatonGlobal->Scale * core::Vec3{0.0f, 0.20f, 0.0f})) < 1e-4f
    );

    Assets.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("Retargeting builds one rig pair per target avatar on the same skeleton", "[anim][retarget]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()}));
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
    (void)Assets.RegisterMemorySkeleton(SourceSkeletonPath, MakeHipsSkeleton(1u));
    (void)Assets.RegisterMemorySkeleton(TargetSkeletonPath, MakeHipsSkeleton(2u));
    Assets.RegisterMemoryAvatar(
        "engine://test_retarget_pair/source_avatar",
        MakeHipsAvatar(SourceSkeletonPath, Identity)
    );
    // Two avatars of the one target skeleton that map its hips differently.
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
    (void)Assets.RegisterMemoryAnimation(ClipPath, LeanClip);

    const auto SpawnRetargeted = [&](world::World& World, const char* AvatarPath) {
        const world::EntityId Entity = World.Spawn(AvatarPath);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
        Mesh.SkeletonAssetPath = core::SkeletonPath(TargetSkeletonPath);
        Mesh.AvatarAssetPath = core::AvatarPath(AvatarPath);
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        World.AddOrReplace<anim::AnimationClipPlayerComponent>(Entity).ClipAssetPath =
            core::AnimationClipPath(ClipPath);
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
    // Each avatar alone in its own engine: the reference pose.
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

    // Both avatars in one engine: each keeps its own rig pair instead of sharing the first one built.
    anim::AnimationEngine Shared;
    world::World World;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Plain = SpawnRetargeted(World, "engine://test_retarget_pair/plain_avatar");
    const world::EntityId Turned = SpawnRetargeted(World, "engine://test_retarget_pair/turned_avatar");
    test::RunAnimationTick(Shared, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(SameRotation(HipsRotation(World, Plain), PlainAlone));
    CHECK(SameRotation(HipsRotation(World, Turned), TurnedAlone));

    // A clip whose source skeleton is not loaded (still loading, in a window) is not played on the target skeleton
    // as it is: the target keeps its bind pose instead of taking the source's joint values.
    Assets.RegisterMemoryAvatar(
        "engine://test_retarget_pair/unloaded_source_avatar",
        MakeHipsAvatar("engine://test_retarget_pair/unloaded_skeleton", Identity)
    );
    asset::AnimationAssetData WaitingClip = LeanClip;
    WaitingClip.SourceAvatarPath = "engine://test_retarget_pair/unloaded_source_avatar";
    (void)Assets.RegisterMemoryAnimation("engine://test_retarget_pair/anim_LeanWaiting", WaitingClip);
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
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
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
    WorldRef.SendRequest(anim::AnimationActionRequest{.Target = WorldRef.MakeRef(Hero), .StateName = "Rolling"});
    std::vector<std::string> Played;
    for (i32 Tick = 0; Tick < 600 && (Played.empty() || !Played.back().empty()); ++Tick) {
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        const std::string& Action = WorldRef.TryGet<anim::AnimatorRuntimeComponent>(Hero)->ActionStateName;
        if (Played.empty() || Played.back() != Action) {
            Played.push_back(Action);
        }
    }
    CHECK(Played == std::vector<std::string>{"Rolling", "GetUpBack", ""});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(
        WorldRef.TryGet<anim::AnimatorRuntimeComponent>(Hero)->ActiveState == anim::LocomotionAnimationState::Grounded
    );
}

TEST_CASE("Root Motion extraction handoff & AgentDispatcher ragdoll live tuning", "[anim][agent][tuning]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-rootmotion-agent";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());

    // 1. Trigger Root-Motion CustomState ("Rolling") -> verify capsule advances -Z (forward) while visual Hips XZ stays
    // locked near character origin!
    const f64 StartZ = WorldRef.TryGet<world::TransformComponent>(Hero)->Position.Z;
    auto* HeroAnimation = WorldRef.TryGet<anim::AnimatorComponent>(Hero);
    REQUIRE(HeroAnimation != nullptr);
    WorldRef.SendRequest(anim::AnimationActionRequest{.Target = WorldRef.MakeRef(Hero), .StateName = "Rolling"});
    WorldRef.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).CurrentTimeSec = 0.0f;
    HeroAnimation->UpperBodyWeight = 0.0f;

    REQUIRE(Engine.StepFrames(48) == 48ULL);
    const f64 EndZ = WorldRef.TryGet<world::TransformComponent>(Hero)->Position.Z;
    CHECK(EndZ < StartZ - 1.2);

    const asset::HumanoidAvatarData* HeroAvatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Hero);
    REQUIRE(HeroAvatar != nullptr);
    const i32 HipsIndex = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::Hips);
    REQUIRE(HipsIndex >= 0);
    const auto HeroModelMatrices = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Hero);
    REQUIRE(std::cmp_less(HipsIndex, HeroModelMatrices.size()));
    CHECK(std::abs(HeroModelMatrices[static_cast<usize>(HipsIndex)][3].z) < 0.12f);

    // 1b. The non-looping "Rolling" action has no on_finish: it must automatically exit to
    // Grounded once clip duration elapses (without getting stuck forever)!
    REQUIRE(Engine.StepFrames(36) == 36ULL);
    const auto* HeroRun = WorldRef.TryGet<anim::AnimatorRuntimeComponent>(Hero);
    REQUIRE(HeroRun != nullptr);
    CHECK(HeroRun->ActiveState == anim::LocomotionAnimationState::Grounded);
    CHECK(HeroRun->ActionStateName.empty());
    REQUIRE(WorldRef.TryGet<anim::AnimationGraphPlayerComponent>(Hero) != nullptr);
    CHECK(WorldRef.TryGet<anim::AnimationGraphPlayerComponent>(Hero)->CustomStateName.empty());

    // 1c. A one-shot upper-body layer ("HitRecoil") finishes by itself, resets its time, leaves the Animator
    // untouched and can be sent again at once.
    const auto HeroUpperBody = [&WorldRef, Hero]() {
        return *WorldRef.TryGet<anim::AnimatorRuntimeComponent>(Hero);
    };
    WorldRef.SendRequest(
        anim::AnimationUpperBodyActionRequest{.Target = WorldRef.MakeRef(Hero), .ActionName = "HitRecoil"}
    );
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(HeroUpperBody().TargetUpperBodyAction == "HitRecoil");
    CHECK(HeroUpperBody().UpperBodyTimeSec > 0.01f);
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    CHECK(HeroUpperBody().UpperBodyActionName.empty());
    CHECK(HeroUpperBody().UpperBodyTimeSec == Catch::Approx(0.0f));
    CHECK(HeroAnimation->UpperBodyAction.empty());

    // Send HitRecoil a second time.
    WorldRef.SendRequest(
        anim::AnimationUpperBodyActionRequest{.Target = WorldRef.MakeRef(Hero), .ActionName = "HitRecoil"}
    );
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(HeroUpperBody().UpperBodyActionName == "HitRecoil");
    CHECK(HeroUpperBody().UpperBodyTimeSec > 0.02f);
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    CHECK(HeroUpperBody().UpperBodyActionName.empty());

    // 1d. Transient Foot IK telemetry fields must be Inspectable (visible in world_query) yet
    // omitted from persistent Serializable scene output!
    const core::Json SavedHero = WorldRef.SerializeEntity(Hero, core::FieldFlags::Serializable);
    REQUIRE(SavedHero.Contains("components"));
    REQUIRE(SavedHero["components"].Contains("FootPlacement"));
    CHECK(SavedHero["components"]["FootPlacement"].Contains("sole_height_m"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].Contains("active"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].Contains("left_foot_target_model"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].Contains("weight"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].Contains("pelvis_height_offset_m"));

    const core::Json InspectedHero = WorldRef.SerializeEntity(Hero, core::FieldFlags::Inspectable);
    CHECK(InspectedHero["components"]["FootPlacementRuntime"].Contains("active"));
    CHECK(InspectedHero["components"]["FootPlacementRuntime"].Contains("left_foot_target_model"));
    CHECK_FALSE(SavedHero["components"].Contains("FootPlacementRuntime"));

    // 2. AgentDispatcher: the ragdoll body values on the entity (entity_patch)
    // domain, entity_inspect.
    agent::AgentDispatcher Dispatcher(Engine);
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

    // 3. Facial Expression & AutoBlink morph weights must remain active while Jolt Ragdoll is active!
    auto* HeroExpression = WorldRef.TryGet<anim::ExpressionComponent>(Hero);
    const auto* HeroRagdoll = WorldRef.TryGet<physics::RagdollComponent>(Hero);
    REQUIRE(HeroExpression != nullptr);
    REQUIRE(HeroRagdoll != nullptr);
    HeroExpression->Happy = 0.85f;
    HeroExpression->AutoBlinkEnabled = true;
    HeroExpression->BlinkIntervalSec = 0.50f;
    HeroExpression->BlinkDurationSec = 0.20f;
    WorldRef.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).BlinkTimerSec = 0.02f;
    WorldRef.SendRequest(
        physics::RagdollActivateRequest{.Target = WorldRef.MakeRef(Hero), .ImpulseNs = core::Vec3{40.0f, 30.0f, 90.0f}}
    );
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    REQUIRE(WorldRef.TryGet<physics::RagdollRuntimeComponent>(Hero)->IsPhysicsActive());
    const auto RagdollMorphs = plana::anim::FindActiveMorphWeights(Engine.GetWorld(), Hero);
    CHECK_FALSE(RagdollMorphs.empty());
    CHECK_FALSE(plana::anim::FindPreviousMorphWeights(Engine.GetWorld(), Hero).empty());

    // 4. Verify Root-Motion YawDeltaRad extraction and parent scale/rotation Hips compensation!
    {
        asset::SkeletonAssetData ScaledRootSkeleton{};
        ScaledRootSkeleton.RootJointIndex = 0u;
        // Root joint has 0.01 scale (cm->m FBX style) and -90 deg X rotation (Z-up root bone)!
        ScaledRootSkeleton.Joints.push_back(
            asset::SkeletonJointDescription{
                .Name = "ArmatureRoot",
                .ParentIndex = -1,
                .BindRotation = glm::angleAxis(glm::radians(-90.0f), core::Vec3{1.0f, 0.0f, 0.0f}),
                .BindScale = core::Vec3{0.01f, 0.01f, 0.01f},
            }
        );
        // Under RotationX(-90) * Scale(0.01), local (0, 0, 94) maps to model (0, +0.94, 0)!
        ScaledRootSkeleton.Joints.push_back(
            asset::SkeletonJointDescription{
                .Name = "Pelvis",
                .ParentIndex = 0,
                .BindTranslation = core::Vec3{0.0f, 0.0f, 94.0f},
                .BindRotation = glm::angleAxis(glm::radians(90.0f), core::Vec3{1.0f, 0.0f, 0.0f}),
            }
        );
        (void)Engine.GetAssetManager().RegisterMemorySkeleton("engine://test_scaled_rig/skeleton", ScaledRootSkeleton);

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

        // Clip rotates Pelvis by +90 deg around model +Y over 1.0s!
        asset::AnimationAssetData TurnClip{};
        TurnClip.ClipName = "Turn90";
        TurnClip.DurationSec = 1.0f;
        TurnClip.KeyframeTimes = {0.0f, 1.0f};
        const core::Quat StartLocalRotation = glm::angleAxis(glm::radians(90.0f), core::Vec3{1.0f, 0.0f, 0.0f});
        // ModelRotation = RotationX(-90) * LocalRotation; for ModelRotation = RotationY(+90), LocalRotation =
        // RotationX(+90) * RotationY(+90).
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
        (void)Engine.GetAssetManager().RegisterMemoryAnimation("engine://test_scaled_rig/anim_Turn90", TurnClip);

        const world::EntityId TurnEntity = WorldRef.Spawn("ScaledRootTurnEntity");
        WorldRef.AddOrReplace<world::TransformComponent>(TurnEntity);
        WorldRef.AddOrReplace<world::MeshComponent>(TurnEntity);
        auto& TurnSkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(TurnEntity);
        TurnSkeleton.SkeletonAssetPath = core::SkeletonPath("engine://test_scaled_rig/skeleton");
        TurnSkeleton.AvatarAssetPath = core::AvatarPath("engine://test_scaled_rig/avatar");
        WorldRef.AddOrReplace<anim::AnimatorComponent>(TurnEntity).EnableRootMotion = true;
        WorldRef.AddOrReplace<anim::AnimationClipPlayerComponent>(
            TurnEntity,
            anim::AnimationClipPlayerComponent{
                .ClipAssetPath = core::AnimationClipPath("engine://test_scaled_rig/anim_Turn90"),
                .Looping = false
            }
        );
        // Pelvis offset is FootPlacement telemetry: pin it after the runtime ground probe (PostPhysics), before
        // Animation.
        WorldRef.AddOrReplace<anim::FootPlacementComponent>(TurnEntity).Enabled = false;
        {
            const test::ScopedTestSystem PinPelvis(
                Engine,
                {
                    .Name = "test.pin_pelvis",
                    .Stage = world::SystemStage::PostPhysics,
                    .Writes = world::Access<anim::FootPlacementRuntimeComponent>(),
                    .Run = [&](world::SystemContext&) {
                        if (auto* TurnFoot = WorldRef.TryGet<anim::FootPlacementRuntimeComponent>(
                                character::CharacterWrite,
                                TurnEntity
                            )) {
                            TurnFoot->PelvisHeightOffsetM = -0.20f;
                        }
                    },
                }
            );
            REQUIRE(Engine.StepFrames(62) == 62ULL);
        }
        const core::Vec3 TurnForward =
            WorldRef.TryGet<world::TransformComponent>(TurnEntity)->Rotation * core::Axis::Forward;
        // +90 deg around +Y turns left: forward -Z -> -X!
        CHECK(TurnForward.x == Catch::Approx(-1.0f).margin(0.05f));
        CHECK(std::abs(TurnForward.z) < 0.08f);
        // PelvisHeightOffsetM (-0.20m) under 0.01-scaled -90X root must place Pelvis at 0.94 - 0.20 = 0.74m!
        const auto TurnModelMatrices = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), TurnEntity);
        REQUIRE(TurnModelMatrices.size() == 2u);
        CHECK(TurnModelMatrices[1][3].y == Catch::Approx(0.74f).margin(0.02f));
        REQUIRE(WorldRef.Despawn(TurnEntity));
    }

    // 5. Turning Root Motion must re-base clip-frame translation into the already-turned character frame:
    // the clip turns +90 deg (facing -Z -> -X), THEN walks 1m along its new facing (clip-frame -X).
    // The character must end ~1m along world -X (not world +Z, which the un-rebased delta produces).
    {
        asset::SkeletonAssetData TurnWalkSkeleton{};
        TurnWalkSkeleton.RootJointIndex = 0u;
        TurnWalkSkeleton.Joints.push_back(
            asset::SkeletonJointDescription{
                .Name = "Hips",
                .ParentIndex = -1,
                .BindTranslation = core::Vec3{0.0f, 0.94f, 0.0f},
            }
        );
        (void)Engine.GetAssetManager().RegisterMemorySkeleton("engine://test_turn_walk_rig/skeleton", TurnWalkSkeleton);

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
            // Rotation (xyzw): 0 deg -> +90 deg yaw during [0, 0.5], then hold.
            Yaw0.x,
            Yaw0.y,
            Yaw0.z,
            Yaw0.w,
            Yaw90.x,
            Yaw90.y,
            Yaw90.z,
            Yaw90.w,
            Yaw90.x,
            Yaw90.y,
            Yaw90.z,
            Yaw90.w,
            // Translation: hold during [0, 0.5], then 1m along clip-frame -X (the turned facing: +90 deg turns left).
            0.0f,
            0.94f,
            0.0f,
            0.0f,
            0.94f,
            0.0f,
            -1.0f,
            0.94f,
            0.0f,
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
        (void)Engine.GetAssetManager().RegisterMemoryAnimation(
            "engine://test_turn_walk_rig/anim_TurnThenWalk",
            TurnWalkClip
        );

        const core::WorldPosition64 StartPosition{30.0, 0.0, 30.0};
        const world::EntityId WalkEntity = WorldRef.Spawn("TurnThenWalkEntity");
        WorldRef.AddOrReplace<world::TransformComponent>(WalkEntity).Position = StartPosition;
        WorldRef.AddOrReplace<world::MeshComponent>(WalkEntity);
        auto& WalkSkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(WalkEntity);
        WalkSkeleton.SkeletonAssetPath = core::SkeletonPath("engine://test_turn_walk_rig/skeleton");
        WalkSkeleton.AvatarAssetPath = core::AvatarPath("engine://test_turn_walk_rig/avatar");
        WorldRef.AddOrReplace<anim::AnimatorComponent>(WalkEntity).EnableRootMotion = true;
        WorldRef.AddOrReplace<anim::AnimationClipPlayerComponent>(
            WalkEntity,
            anim::AnimationClipPlayerComponent{
                .ClipAssetPath = core::AnimationClipPath("engine://test_turn_walk_rig/anim_TurnThenWalk"),
                .Looping = false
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

        // 5b. Swapping the avatar re-resolves the Hips T-pose, so the cached clip-start yaw must be
        // re-measured: with a T-pose yawed +90 deg the same clip still turns +90 deg (-X -> +Z) and then
        // walks 1m along the new facing. A stale yaw base moves the character along world +X instead.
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
        REQUIRE(WorldRef.Despawn(WalkEntity));
    }
    const core::Json AllResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "world_query"},
        {"params", {{"include_resources", true}, {"limit", 0}}},
    });
    REQUIRE(AllResponse.Contains("result"));
    CHECK_FALSE(AllResponse["result"]["resources"].Contains("ragdoll"));
    CHECK_FALSE(AllResponse["result"]["resources"].Contains("animation_graph"));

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
    CHECK(WorldRef.TryGet<physics::RagdollComponent>(Hero)->TotalMassKg == Catch::Approx(84.0f));

    // 3. The graph file is not a tuning domain: a changed document replaces it while the character plays.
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
            .Get(test::BlendSpaceGraph)
            ->UpperBodyLayers.at("Wave")
            .ChestFeatherWeight == Catch::Approx(0.95f)
    );
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    Engine.Shutdown();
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
        Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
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
        WorldRef.SendRequest(anim::AnimationActionRequest{.Target = WorldRef.MakeRef(Hero), .StateName = "Rolling"});
        WorldRef.GetOrAdd<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Hero).CurrentTimeSec = 0.0f;
    };

    REQUIRE(Reference.StepFrames(12) == 12ULL);
    REQUIRE(Rebuilt.StepFrames(12) == 12ULL);
    StartRoll(Reference);
    StartRoll(Rebuilt);
    // Mid state transition: the cross-fade pose, state clock, and SpringBone tails are all carried state.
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

    // The runtime component is visible to inspection but never written to a scene file.
    CHECK(RebuiltWorld.SerializeEntity(RebuiltHero, core::FieldFlags::Inspectable)["components"].Contains(
        "AnimatorRuntime"
    ));
    CHECK_FALSE(RebuiltWorld.SerializeEntity(RebuiltHero, core::FieldFlags::Serializable)["components"].Contains(
        "AnimatorRuntime"
    ));

    Rebuilt.GetAnimationEngine().ResetCaches();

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
        Reference.GetWorld().TryGet<world::TransformComponent>(ReferenceHero)->Position.Z ==
        Catch::Approx(RebuiltWorld.TryGet<world::TransformComponent>(RebuiltHero)->Position.Z).margin(1.0e-6)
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
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()}));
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
    (void)Assets.RegisterMemorySkeleton(SourceSkeletonPath, Source);
    (void)Assets.RegisterMemorySkeleton(TargetSkeletonPath, Target);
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

    // A forward kick of the thigh, as a clip of the source skeleton and as one cooked for the target itself.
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
    (void)Assets.RegisterMemoryAnimation(
        "engine://test_mmd_retarget/anim_Retargeted",
        MakeKickClip(1u, "engine://test_mmd_retarget/source_avatar")
    );
    (void)Assets.RegisterMemoryAnimation("engine://test_mmd_retarget/anim_Own", MakeKickClip(TargetThigh, {}));

    const auto ThighRotationPlaying = [&](const char* ClipPath) {
        anim::AnimationEngine Engine;
        world::World World;
        anim::AnimationEngine::RegisterComponents(World);
        const world::EntityId Entity = World.Spawn("MmdLeg");
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
        Mesh.SkeletonAssetPath = core::SkeletonPath(TargetSkeletonPath);
        Mesh.AvatarAssetPath = core::AvatarPath("engine://test_mmd_retarget/target_avatar");
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        World.AddOrReplace<anim::AnimationClipPlayerComponent>(Entity).ClipAssetPath =
            core::AnimationClipPath(ClipPath);
        test::RunAnimationTick(Engine, World, Assets, Jobs, 1.0f / 60.0f);
        const auto Matrices = plana::anim::FindModelSpaceMatrices(World, Entity);
        REQUIRE(Matrices.size() == Target.Joints.size());
        return glm::quat_cast(Matrices[TargetThigh]);
    };
    const auto SameRotation = [](const core::Quat& A, const core::Quat& B) {
        return std::abs(glm::dot(A, B)) > 0.99999f;
    };

    // Retargeted: the IK bone stays at bind, so solving its chain would pull the leg straight down again.
    CHECK(SameRotation(ThighRotationPlaying("engine://test_mmd_retarget/anim_Retargeted"), Kick));
    // The rig's own clip (a VMD) leaves its IK chain on, as MMD does: the leg goes back to the IK bone.
    CHECK_FALSE(SameRotation(ThighRotationPlaying("engine://test_mmd_retarget/anim_Own"), Kick));

    Assets.Shutdown();
    Jobs.Shutdown();
}
