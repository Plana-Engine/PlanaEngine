#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimComponents.h"
#include "plana/anim/AnimGraph.h"
#include "plana/anim/AnimRuntimeComponent.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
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

}  // namespace

TEST_CASE(
    "M5 2D BlendSpace weights, cross-rig A-pose retargeting, upper-body masks, & notifies",
    "[anim][retarget][m5]"
) {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    anim::AnimationSystem AnimSys;
    REQUIRE(AnimSys.GetGraphStore().LoadFromFile(Vfs, "engine://config/humanoid_locomotion.animgraph.json"));
    const anim::AnimGraphProfile* DefaultProfile = AnimSys.GetGraphStore().FindProfile("default");
    REQUIRE(DefaultProfile != nullptr);
    REQUIRE(DefaultProfile->LocomotionSamples2D.size() >= 6u);

    // 1. Verify 2D Gradient Band Interpolation partition-of-unity & exact sample reproduction.
    std::vector<f32> Weights;
    for (usize SampleIdx = 0; SampleIdx < DefaultProfile->LocomotionSamples2D.size(); ++SampleIdx) {
        anim::EvaluateBlendSpace2DWeights(
            DefaultProfile->LocomotionSamples2D,
            DefaultProfile->LocomotionSamples2D[SampleIdx].VelocityLocal,
            Weights
        );
        REQUIRE(Weights.size() == DefaultProfile->LocomotionSamples2D.size());
        CHECK(Weights[SampleIdx] == Catch::Approx(1.0f).margin(1e-4f));
    }

    for (int X = -3; X <= 3; ++X) {
        for (int Z = -3; Z <= 3; ++Z) {
            const core::Vec2 Query{static_cast<f32>(X) * 1.3f, static_cast<f32>(Z) * 1.9f};
            anim::EvaluateBlendSpace2DWeights(DefaultProfile->LocomotionSamples2D, Query, Weights);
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
    anim::AnimationSystem::RegisterComponents(World);
    AnimSys.BindWorldLifecycle(World);

    const world::EntityId MpfbEnt = World.CreateEntity("MpfbRef");
    {
        World.AddOrReplace<world::TransformComponent>(MpfbEnt);
        auto& MpfbMesh = World.AddOrReplace<anim::SkeletalMeshComponent>(MpfbEnt);
        MpfbMesh.MeshAssetPath = "mpfb2_human";
        MpfbMesh.SkeletonAssetPath = "mpfb2_human/skeleton";
        MpfbMesh.AvatarAssetPath = "mpfb2_human/avatar";
        auto& InitMpfbAnim = World.AddOrReplace<anim::AnimatorComponent>(MpfbEnt);
        InitMpfbAnim.Mode = anim::AnimPlaybackMode::AnimGraph;
        InitMpfbAnim.AnimGraphProfile = "default";
    }

    const world::EntityId VroidEnt = World.CreateEntity("VroidHeroineRetargeted");
    {
        World.AddOrReplace<world::TransformComponent>(VroidEnt);
        auto& VroidMesh = World.AddOrReplace<anim::SkeletalMeshComponent>(VroidEnt);
        VroidMesh.MeshAssetPath = "vroid_sample_a";
        VroidMesh.SkeletonAssetPath = "vroid_sample_a/skeleton";
        VroidMesh.AvatarAssetPath = "vroid_sample_a/avatar";
        auto& InitVroidAnim = World.AddOrReplace<anim::AnimatorComponent>(VroidEnt);
        InitVroidAnim.Mode = anim::AnimPlaybackMode::AnimGraph;
        InitVroidAnim.AnimGraphProfile = "default";
    }

    auto* VroidAnim = World.TryGet<anim::AnimatorComponent>(VroidEnt);
    REQUIRE(VroidAnim != nullptr);

    AnimSys.Step(World, Assets, Jobs, 1.0f / 60.0f, true);

    const auto MpfbPalette = AnimSys.FindSkinningPalette(MpfbEnt);
    const auto VroidPalette = AnimSys.FindSkinningPalette(VroidEnt);
    const auto MpfbModel = AnimSys.FindModelSpaceMatrices(MpfbEnt);
    const auto VroidModel = AnimSys.FindModelSpaceMatrices(VroidEnt);
    REQUIRE_FALSE(MpfbPalette.empty());
    REQUIRE_FALSE(VroidPalette.empty());
    REQUIRE_FALSE(MpfbModel.empty());
    REQUIRE_FALSE(VroidModel.empty());

    for (const core::Mat4& Matrix : VroidPalette) {
        for (int C = 0; C < 4; ++C) {
            for (int R = 0; R < 4; ++R) {
                REQUIRE(std::isfinite(Matrix[C][R]));
            }
        }
    }

    const asset::HumanoidAvatarData* MpfbAvatar = AnimSys.FindEntityAvatar(MpfbEnt);
    const asset::HumanoidAvatarData* VroidAvatar = AnimSys.FindEntityAvatar(VroidEnt);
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
    const auto ComputeArmSlope = [](const asset::HumanoidAvatarData& Av, std::span<const core::Mat4> ModelMats) {
        const i32 Shoulder = Av.FindJointIndex(asset::HumanoidBoneId::LeftUpperArm);
        const i32 Hand = Av.FindJointIndex(asset::HumanoidBoneId::LeftHand);
        const core::Vec3 P0{ModelMats[static_cast<usize>(Shoulder)][3]};
        const core::Vec3 P1{ModelMats[static_cast<usize>(Hand)][3]};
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
        const i32 VroidIdx1 = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftIndexProximal);
        const i32 VroidIdx3 = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftIndexDistal);
        REQUIRE(VroidElbow >= 0);
        REQUIRE(VroidHand >= 0);
        REQUIRE(VroidIdx1 >= 0);
        REQUIRE(VroidIdx3 >= 0);
        const core::Vec3 ForearmDirection = glm::normalize(
            core::Vec3{VroidModel[static_cast<usize>(VroidHand)][3]} -
            core::Vec3{VroidModel[static_cast<usize>(VroidElbow)][3]}
        );
        const core::Vec3 FingerDirection = glm::normalize(
            core::Vec3{VroidModel[static_cast<usize>(VroidIdx3)][3]} -
            core::Vec3{VroidModel[static_cast<usize>(VroidIdx1)][3]}
        );
        CHECK(glm::dot(ForearmDirection, FingerDirection) > 0.55f);
    }

    // Verify local-space additive blending exactness on non-identity reference joint rotations:
    // Base == Ref with Weight == 1.0 must reproduce LayerPose exactly!
    {
        asset::SkeletonAssetData OneJointSkel{};
        OneJointSkel.Joints.push_back(
            asset::SkeletonJointDesc{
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
        anim::ApplyUpperBodyLayerBlend(OneJointSkel, LayerPose, FullMask, 1.0f, true, BasePose, RefPose);
        CHECK(std::abs(glm::dot(BasePose[0].Rotation, ExpectedLayer)) == Catch::Approx(1.0f).margin(1e-5f));
    }

    // 3. Upper-Body Bone Mask ("Wave") & Additive Layer ("HitRecoil") preserve lower-body pose!
    VroidAnim->LocalMoveVelocity = core::Vec2{0.0f, 2.5f};
    VroidAnim->LocomotionSpeedMps = 2.5f;
    VroidAnim->UpperBodyAction.clear();
    VroidAnim->UpperBodyWeight = 0.0f;
    AnimSys.Step(World, Assets, Jobs, 0.10f, true);

    const i32 RightFootIdx = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
    const i32 RightHandIdx = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightHand);
    const i32 ChestIdx = VroidAvatar->FindJointIndex(asset::HumanoidBoneId::Chest);
    REQUIRE(RightFootIdx >= 0);
    REQUIRE(RightHandIdx >= 0);
    REQUIRE(ChestIdx >= 0);

    const core::Vec3 BaseFootPos{AnimSys.FindModelSpaceMatrices(VroidEnt)[static_cast<usize>(RightFootIdx)][3]};
    const core::Vec3 BaseHandPos{AnimSys.FindModelSpaceMatrices(VroidEnt)[static_cast<usize>(RightHandIdx)][3]};
    const core::Quat BaseChestRot =
        glm::quat_cast(AnimSys.FindModelSpaceMatrices(VroidEnt)[static_cast<usize>(ChestIdx)]);

    VroidAnim->UpperBodyAction = "Wave";
    VroidAnim->UpperBodyWeight = 1.0f;
    VroidAnim->UpperBodyTimeSeconds = 0.25f;
    AnimSys.Step(World, Assets, Jobs, 0.0f, true);

    const core::Vec3 MaskedFootPos{AnimSys.FindModelSpaceMatrices(VroidEnt)[static_cast<usize>(RightFootIdx)][3]};
    const core::Vec3 MaskedHandPos{AnimSys.FindModelSpaceMatrices(VroidEnt)[static_cast<usize>(RightHandIdx)][3]};
    CHECK(glm::distance(BaseFootPos, MaskedFootPos) < 1e-4f);
    CHECK(glm::distance(BaseHandPos, MaskedHandPos) > 0.15f);

    VroidAnim->UpperBodyAction = "HitRecoil";
    VroidAnim->UpperBodyWeight = 1.0f;
    VroidAnim->UpperBodyTimeSeconds = 0.12f;
    AnimSys.Step(World, Assets, Jobs, 0.0f, true);

    const core::Vec3 AdditiveFootPos{AnimSys.FindModelSpaceMatrices(VroidEnt)[static_cast<usize>(RightFootIdx)][3]};
    const core::Quat AdditiveChestRot =
        glm::quat_cast(AnimSys.FindModelSpaceMatrices(VroidEnt)[static_cast<usize>(ChestIdx)]);
    CHECK(glm::distance(BaseFootPos, AdditiveFootPos) < 1e-4f);
    CHECK(std::abs(glm::dot(BaseChestRot, AdditiveChestRot)) < 0.999f);

    // 4. Deterministic Locomotion Footstep Notifies & SocketAttachment sync.
    const world::EntityId Baton = World.CreateEntity("TestBaton");
    World.AddOrReplace<world::TransformComponent>(Baton);
    auto& Sock = World.AddOrReplace<anim::SocketAttachmentComponent>(Baton);
    Sock.Target = World.MakeRef(World.FindEntityByName("VroidHeroineRetargeted"));
    Sock.SocketName = "RightHandSocket";
    Sock.LocalOffset = core::Vec3{0.0f, 0.10f, 0.0f};

    std::vector<anim::AnimNotifyEvent> Notifies;
    AnimSys.DrainNotifyEvents(Notifies);
    Notifies.clear();

    bool SawLeftFootstep = false;
    bool SawRightFootstep = false;
    for (int Tick = 0; Tick < 90; ++Tick) {
        AnimSys.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
        std::vector<anim::AnimNotifyEvent> StepNotifies;
        AnimSys.DrainNotifyEvents(StepNotifies);
        for (const anim::AnimNotifyEvent& Ev : StepNotifies) {
            if (Ev.Entity == VroidEnt && Ev.EventName == "FootstepLeft") {
                SawLeftFootstep = true;
            }
            if (Ev.Entity == VroidEnt && Ev.EventName == "FootstepRight") {
                SawRightFootstep = true;
            }
        }
    }
    CHECK(SawLeftFootstep);
    CHECK(SawRightFootstep);
    CHECK(World.TryGet<world::TransformComponent>(Baton)->Position.Y > 0.60);

    Assets.Shutdown();
    Jobs.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE(
    "M5 Root Motion extraction handoff & AgentDispatcher animgraph/ragdoll live tuning",
    "[anim][agent][tuning][m5]"
) {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m5-rootmotion-agent";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Disabled;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDirectory = GetContentDirectory().string();
    Cfg.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
    Cfg.FixedTimestepSeconds = 1.0 / 60.0;
    Cfg.DeterministicClock = true;
    Cfg.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Cfg));
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());

    // 1. Trigger Root-Motion CustomState ("Rolling") -> verify capsule advances +Z while visual Hips XZ stays
    // locked near character origin!
    const f64 StartZ = WorldRef.TryGet<world::TransformComponent>(Hero)->Position.Z;
    auto* HeroAnim = WorldRef.TryGet<anim::AnimatorComponent>(Hero);
    REQUIRE(HeroAnim != nullptr);
    HeroAnim->LocomotionState = anim::LocomotionAnimState::CustomState;
    HeroAnim->CustomStateName = "Rolling";
    HeroAnim->CurrentTimeSeconds = 0.0f;
    HeroAnim->UpperBodyWeight = 0.0f;

    REQUIRE(Engine.StepFrames(48) == 48ULL);
    const f64 EndZ = WorldRef.TryGet<world::TransformComponent>(Hero)->Position.Z;
    CHECK(EndZ > StartZ + 1.2);

    const asset::HumanoidAvatarData* HeroAvatar = Engine.GetAnimation().FindEntityAvatar(Hero);
    REQUIRE(HeroAvatar != nullptr);
    const i32 HipsIdx = HeroAvatar->FindJointIndex(asset::HumanoidBoneId::Hips);
    REQUIRE(HipsIdx >= 0);
    const auto HeroModelMats = Engine.GetAnimation().FindModelSpaceMatrices(Hero);
    REQUIRE(std::cmp_less(HipsIdx, HeroModelMats.size()));
    CHECK(std::abs(HeroModelMats[static_cast<usize>(HipsIdx)][3].z) < 0.12f);

    // 1b. Non-looping "Rolling" state with "on_finish": "Grounded" must automatically exit to
    // Grounded once clip duration elapses (without getting stuck forever)!
    REQUIRE(Engine.StepFrames(36) == 36ULL);
    CHECK(HeroAnim->LocomotionState == anim::LocomotionAnimState::Grounded);
    CHECK(HeroAnim->CustomStateName.empty());

    // 1c. Non-looping Upper-Body layer ("HitRecoil") must automatically finish, reset time/weight,
    // and support immediate re-triggering!
    HeroAnim->UpperBodyAction = "HitRecoil";
    HeroAnim->UpperBodyWeight = 1.0f;
    HeroAnim->UpperBodyTimeSeconds = 0.0f;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(HeroAnim->UpperBodyTimeSeconds > 0.01f);
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    CHECK(HeroAnim->UpperBodyAction.empty());
    CHECK(HeroAnim->UpperBodyWeight == Catch::Approx(0.0f));
    CHECK(HeroAnim->UpperBodyTimeSeconds == Catch::Approx(0.0f));

    // Re-trigger HitRecoil a second time without manually touching UpperBodyTimeSeconds!
    HeroAnim->UpperBodyAction = "HitRecoil";
    HeroAnim->UpperBodyWeight = 1.0f;
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(HeroAnim->UpperBodyAction == "HitRecoil");
    CHECK(HeroAnim->UpperBodyTimeSeconds > 0.02f);
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    CHECK(HeroAnim->UpperBodyAction.empty());

    // 1d. Transient Foot IK telemetry fields must be Inspectable (visible in world.query) yet
    // omitted from persistent Serializable scene output!
    const nlohmann::json SavedHero = WorldRef.SerializeEntity(Hero, core::FieldFlags::Serializable);
    REQUIRE(SavedHero.contains("components"));
    REQUIRE(SavedHero["components"].contains("FootPlacement"));
    CHECK(SavedHero["components"]["FootPlacement"].contains("sole_height_m"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].contains("active"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].contains("left_foot_target_model"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].contains("weight"));
    CHECK_FALSE(SavedHero["components"]["FootPlacement"].contains("pelvis_height_offset_m"));

    const nlohmann::json InspectedHero = WorldRef.SerializeEntity(Hero, core::FieldFlags::Inspectable);
    CHECK(InspectedHero["components"]["FootPlacement"].contains("active"));
    CHECK(InspectedHero["components"]["FootPlacement"].contains("left_foot_target_model"));

    // 2. AgentDispatcher M5 "ragdoll" and "animgraph" live tuning domains + per-entity subsystem.inspect.
    agent::AgentDispatcher Dispatcher(Engine);
    const nlohmann::json AnimEntityInspect = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 10},
        {"method", "subsystem.inspect"},
        {"params", {{"subsystem", "anim"}, {"name", "VrmHeroine"}}},
    });
    REQUIRE(AnimEntityInspect.contains("result"));
    CHECK(AnimEntityInspect["result"]["active_state"] == "Grounded");
    CHECK(AnimEntityInspect["result"].contains("blend_space_2d"));
    CHECK(AnimEntityInspect["result"].contains("avatar"));
    CHECK(AnimEntityInspect["result"].contains("retarget_bindings"));
    CHECK(AnimEntityInspect["result"].contains("active_morphs"));
    CHECK(AnimEntityInspect["result"].contains("ik_state"));

    const nlohmann::json AllEntityInspect = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 11},
        {"method", "subsystem.inspect"},
        {"params", {{"subsystem", "all"}, {"name", "VrmHeroine"}}},
    });
    REQUIRE(AllEntityInspect.contains("result"));
    CHECK(AllEntityInspect["result"].contains("world"));
    CHECK(AllEntityInspect["result"].contains("physics"));
    CHECK(AllEntityInspect["result"].contains("anim"));

    // 3. Facial Expression & AutoBlink morph weights must remain active while Jolt Ragdoll is active!
    auto* HeroExpr = WorldRef.TryGet<anim::ExpressionComponent>(Hero);
    auto* HeroRag = WorldRef.TryGet<physics::RagdollComponent>(Hero);
    REQUIRE(HeroExpr != nullptr);
    REQUIRE(HeroRag != nullptr);
    HeroExpr->Happy = 0.85f;
    HeroExpr->AutoBlinkEnabled = true;
    HeroExpr->BlinkIntervalSec = 0.50f;
    HeroExpr->BlinkDurationSec = 0.20f;
    HeroExpr->BlinkTimerSec = 0.02f;
    HeroRag->TriggerRequested = true;
    HeroRag->PendingImpulseNs = core::Vec3{40.0f, 30.0f, 90.0f};
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    REQUIRE(HeroRag->IsPhysicsActive());
    const auto RagdollMorphs = Engine.GetAnimation().FindActiveMorphWeights(Hero);
    CHECK_FALSE(RagdollMorphs.empty());
    CHECK_FALSE(Engine.GetAnimation().FindPrevMorphWeights(Hero).empty());

    // 4. Verify Root-Motion YawDeltaRad extraction and parent scale/rotation Hips compensation!
    {
        asset::SkeletonAssetData ScaledRootSkel{};
        ScaledRootSkel.RootJointIndex = 0u;
        // Root joint has 0.01 scale (cm->m FBX style) and -90 deg X rotation (Z-up root bone)!
        ScaledRootSkel.Joints.push_back(
            asset::SkeletonJointDesc{
                .Name = "ArmatureRoot",
                .ParentIndex = -1,
                .BindRotation = glm::angleAxis(glm::radians(-90.0f), core::Vec3{1.0f, 0.0f, 0.0f}),
                .BindScale = core::Vec3{0.01f, 0.01f, 0.01f},
            }
        );
        // Under RotX(-90) * Scale(0.01), local (0, 0, 94) maps to model (0, +0.94, 0)!
        ScaledRootSkel.Joints.push_back(
            asset::SkeletonJointDesc{
                .Name = "Pelvis",
                .ParentIndex = 0,
                .BindTranslation = core::Vec3{0.0f, 0.0f, 94.0f},
                .BindRotation = glm::angleAxis(glm::radians(90.0f), core::Vec3{1.0f, 0.0f, 0.0f}),
            }
        );
        (void)Engine.GetAssetManager().RegisterMemorySkeleton("test_scaled_rig/skeleton", ScaledRootSkel);

        asset::HumanoidAvatarData ScaledAvatar{};
        ScaledAvatar.SkeletonLogicalPath = "test_scaled_rig/skeleton";
        ScaledAvatar.ReferenceHipsHeightM = 0.94f;
        {
            asset::HumanoidBoneMapping HipsMap{};
            HipsMap.JointName = "Pelvis";
            HipsMap.JointIndex = 1;
            HipsMap.BindModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            HipsMap.TPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            ScaledAvatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)] = std::move(HipsMap);
        }
        Engine.GetAssetManager().RegisterMemoryAvatar("test_scaled_rig/avatar", ScaledAvatar);

        // Clip rotates Pelvis by +90 deg around model +Y over 1.0s!
        asset::AnimationAssetData TurnClip{};
        TurnClip.ClipName = "Turn90";
        TurnClip.DurationSeconds = 1.0f;
        TurnClip.KeyframeTimes = {0.0f, 1.0f};
        const core::Quat StartLocalRot = glm::angleAxis(glm::radians(90.0f), core::Vec3{1.0f, 0.0f, 0.0f});
        // ModelRot = RotX(-90) * LocalRot; for ModelRot = RotY(+90), LocalRot = RotX(+90) * RotY(+90).
        const core::Quat EndLocalRot =
            glm::normalize(StartLocalRot * glm::angleAxis(glm::half_pi<f32>(), core::Vec3{0.0f, 1.0f, 0.0f}));
        TurnClip.KeyframeValues = {
            StartLocalRot.x,
            StartLocalRot.y,
            StartLocalRot.z,
            StartLocalRot.w,
            EndLocalRot.x,
            EndLocalRot.y,
            EndLocalRot.z,
            EndLocalRot.w,
        };
        {
            asset::AnimationChannelBinaryDesc RotChan{};
            RotChan.TargetJointIndex = 1u;
            RotChan.TargetProperty = asset::AnimationTargetProperty::Rotation;
            RotChan.Interpolation = asset::AnimationInterpolation::Linear;
            RotChan.FirstTimeIndex = 0u;
            RotChan.FirstValueIndex = 0u;
            RotChan.SampleCount = 2u;
            TurnClip.Channels.push_back(RotChan);
        }
        (void)Engine.GetAssetManager().RegisterMemoryAnimation("test_scaled_rig/anim_Turn90", TurnClip);

        const world::EntityId TurnEnt = WorldRef.CreateEntity("ScaledRootTurnEntity");
        WorldRef.AddOrReplace<world::TransformComponent>(TurnEnt);
        auto& TurnSkel = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(TurnEnt);
        TurnSkel.MeshAssetPath = "mpfb2_human";
        TurnSkel.SkeletonAssetPath = "test_scaled_rig/skeleton";
        TurnSkel.AvatarAssetPath = "test_scaled_rig/avatar";
        auto& TurnAnim = WorldRef.AddOrReplace<anim::AnimatorComponent>(TurnEnt);
        TurnAnim.Mode = anim::AnimPlaybackMode::SingleClip;
        TurnAnim.ClipAssetPath = "test_scaled_rig/anim_Turn90";
        TurnAnim.Looping = false;
        TurnAnim.EnableRootMotion = true;
        // Pelvis offset is FootPlacement telemetry: pin it after the runtime ground probe (PostPhysics), before Anim.
        WorldRef.AddOrReplace<anim::FootPlacementComponent>(TurnEnt).Enabled = false;
        const u64 PinPelvisHook = Engine.RegisterStageCallback(
            runtime::FrameStage::PostPhysics,
            [&](const runtime::FrameContext&, core::JobSystem&, core::LinearAllocator&) {
                if (auto* TurnFoot = WorldRef.TryGet<anim::FootPlacementComponent>(TurnEnt)) {
                    TurnFoot->PelvisHeightOffsetM = -0.20f;
                }
            }
        );

        REQUIRE(Engine.StepFrames(62) == 62ULL);
        Engine.UnregisterStageCallback(runtime::FrameStage::PostPhysics, PinPelvisHook);
        const core::Vec3 TurnFwd =
            WorldRef.TryGet<world::TransformComponent>(TurnEnt)->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
        // +90 deg around +Y rotates +Z -> +X!
        CHECK(TurnFwd.x == Catch::Approx(1.0f).margin(0.05f));
        CHECK(std::abs(TurnFwd.z) < 0.08f);
        // PelvisHeightOffsetM (-0.20m) under 0.01-scaled -90X root must place Pelvis at 0.94 - 0.20 = 0.74m!
        const auto TurnModelMats = Engine.GetAnimation().FindModelSpaceMatrices(TurnEnt);
        REQUIRE(TurnModelMats.size() == 2u);
        CHECK(TurnModelMats[1][3].y == Catch::Approx(0.74f).margin(0.02f));
        REQUIRE(WorldRef.DestroyEntity(TurnEnt));
    }

    // 5. Turning Root Motion must re-base clip-frame translation into the already-turned character frame:
    // the clip turns +90 deg (facing +Z -> +X), THEN walks 1m along its new facing (clip-frame +X).
    // The character must end ~1m along world +X (not world -Z, which the un-rebased delta produces).
    {
        asset::SkeletonAssetData TurnWalkSkel{};
        TurnWalkSkel.RootJointIndex = 0u;
        TurnWalkSkel.Joints.push_back(
            asset::SkeletonJointDesc{
                .Name = "Hips",
                .ParentIndex = -1,
                .BindTranslation = core::Vec3{0.0f, 0.94f, 0.0f},
            }
        );
        (void)Engine.GetAssetManager().RegisterMemorySkeleton("test_turn_walk_rig/skeleton", TurnWalkSkel);

        asset::HumanoidAvatarData TurnWalkAvatar{};
        TurnWalkAvatar.SkeletonLogicalPath = "test_turn_walk_rig/skeleton";
        TurnWalkAvatar.ReferenceHipsHeightM = 0.94f;
        {
            asset::HumanoidBoneMapping HipsMap{};
            HipsMap.JointName = "Hips";
            HipsMap.JointIndex = 0;
            HipsMap.BindModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            HipsMap.TPoseModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            TurnWalkAvatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)] = std::move(HipsMap);
        }
        Engine.GetAssetManager().RegisterMemoryAvatar("test_turn_walk_rig/avatar", TurnWalkAvatar);

        const core::Quat Yaw0{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Quat Yaw90 = glm::angleAxis(glm::half_pi<f32>(), core::Vec3{0.0f, 1.0f, 0.0f});
        asset::AnimationAssetData TurnWalkClip{};
        TurnWalkClip.ClipName = "TurnThenWalk";
        TurnWalkClip.DurationSeconds = 1.0f;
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
            // Translation: hold during [0, 0.5], then +1m along clip-frame +X (the turned facing).
            0.0f,
            0.94f,
            0.0f,
            0.0f,
            0.94f,
            0.0f,
            1.0f,
            0.94f,
            0.0f,
        };
        {
            asset::AnimationChannelBinaryDesc RotChan{};
            RotChan.TargetJointIndex = 0u;
            RotChan.TargetProperty = asset::AnimationTargetProperty::Rotation;
            RotChan.Interpolation = asset::AnimationInterpolation::Linear;
            RotChan.FirstTimeIndex = 0u;
            RotChan.FirstValueIndex = 0u;
            RotChan.SampleCount = 3u;
            TurnWalkClip.Channels.push_back(RotChan);

            asset::AnimationChannelBinaryDesc PosChan{};
            PosChan.TargetJointIndex = 0u;
            PosChan.TargetProperty = asset::AnimationTargetProperty::Translation;
            PosChan.Interpolation = asset::AnimationInterpolation::Linear;
            PosChan.FirstTimeIndex = 0u;
            PosChan.FirstValueIndex = 12u;
            PosChan.SampleCount = 3u;
            TurnWalkClip.Channels.push_back(PosChan);
        }
        (void)Engine.GetAssetManager().RegisterMemoryAnimation("test_turn_walk_rig/anim_TurnThenWalk", TurnWalkClip);

        const core::WorldPos64 StartPos{30.0, 0.0, 30.0};
        const world::EntityId WalkEnt = WorldRef.CreateEntity("TurnThenWalkEntity");
        WorldRef.AddOrReplace<world::TransformComponent>(WalkEnt).Position = StartPos;
        auto& WalkSkel = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(WalkEnt);
        WalkSkel.MeshAssetPath = "mpfb2_human";
        WalkSkel.SkeletonAssetPath = "test_turn_walk_rig/skeleton";
        WalkSkel.AvatarAssetPath = "test_turn_walk_rig/avatar";
        auto& WalkAnim = WorldRef.AddOrReplace<anim::AnimatorComponent>(WalkEnt);
        WalkAnim.Mode = anim::AnimPlaybackMode::SingleClip;
        WalkAnim.ClipAssetPath = "test_turn_walk_rig/anim_TurnThenWalk";
        WalkAnim.Looping = false;
        WalkAnim.EnableRootMotion = true;

        REQUIRE(Engine.StepFrames(75) == 75ULL);
        const auto* WalkTransform = WorldRef.TryGet<world::TransformComponent>(WalkEnt);
        REQUIRE(WalkTransform != nullptr);
        const core::Vec3 WalkFwd = WalkTransform->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
        CHECK(WalkFwd.x == Catch::Approx(1.0f).margin(0.05f));
        const core::DVec3 Moved = WalkTransform->Position.OffsetFrom(StartPos);
        CHECK(Moved.x == Catch::Approx(1.0).margin(0.06));
        CHECK(std::abs(Moved.z) < 0.06);

        // 5b. Swapping the avatar re-resolves the Hips T-pose, so the cached clip-start yaw must be
        // re-measured: with a T-pose yawed +90 deg the same clip still turns +90 deg (+X -> -Z) and then
        // walks 1m along the new facing. A stale yaw base moves the character along world -X instead.
        asset::HumanoidAvatarData TurnedAvatar = TurnWalkAvatar;
        {
            auto& HipsMap = TurnedAvatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)];
            HipsMap.BindModelRotation = Yaw90;
            HipsMap.TPoseModelRotation = Yaw90;
        }
        Engine.GetAssetManager().RegisterMemoryAvatar("test_turn_walk_rig/avatar_turned", TurnedAvatar);

        auto* SwapSkel = WorldRef.TryGet<anim::SkeletalMeshComponent>(WalkEnt);
        auto* SwapAnim = WorldRef.TryGet<anim::AnimatorComponent>(WalkEnt);
        REQUIRE(SwapSkel != nullptr);
        REQUIRE(SwapAnim != nullptr);
        SwapSkel->AvatarAssetPath = "test_turn_walk_rig/avatar_turned";
        SwapAnim->CurrentTimeSeconds = 0.0f;
        const core::WorldPos64 SwapStartPos = WalkTransform->Position;

        REQUIRE(Engine.StepFrames(75) == 75ULL);
        const auto* SwapTransform = WorldRef.TryGet<world::TransformComponent>(WalkEnt);
        REQUIRE(SwapTransform != nullptr);
        const core::Vec3 SwapFwd = SwapTransform->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
        CHECK(SwapFwd.z == Catch::Approx(-1.0f).margin(0.05f));
        const core::DVec3 SwapMoved = SwapTransform->Position.OffsetFrom(SwapStartPos);
        CHECK(SwapMoved.z == Catch::Approx(-1.0).margin(0.06));
        CHECK(std::abs(SwapMoved.x) < 0.06);
        REQUIRE(WorldRef.DestroyEntity(WalkEnt));
    }
    const nlohmann::json AllResp = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "tuning.get"},
        {"params", {{"domain", "all"}}},
    });
    REQUIRE(AllResp.contains("result"));
    CHECK(AllResp["result"].contains("ragdoll"));
    CHECK(AllResp["result"].contains("animgraph"));

    const nlohmann::json BadRagPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tuning.patch"},
        {"params", {{"domain", "ragdoll"}, {"total_mass_kg", -20.0f}}},
    });
    CHECK(BadRagPatch.contains("error"));

    const nlohmann::json GoodRagPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tuning.patch"},
        {"params", {{"domain", "ragdoll"}, {"total_mass_kg", 84.0f}}},
    });
    REQUIRE(GoodRagPatch.contains("result"));
    CHECK(Engine.GetPhysics().GetRagdollTuning().GetProfile("default").TotalMassKg == Catch::Approx(84.0f));

    const nlohmann::json GoodAnimPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "tuning.patch"},
        {"params",
         {{"domain", "animgraph"},
          {"profiles", {{"default", {{"upper_body_layers", {{"Wave", {{"chest_feather", 0.95f}}}}}}}}}}},
    });
    REQUIRE(GoodAnimPatch.contains("result"));
    CHECK(
        Engine.GetAnimation().GetGraphStore().FindProfile("default")->UpperBodyLayers.at("Wave").ChestFeatherWeight ==
        Catch::Approx(0.95f)
    );

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE(
    "Animation carried state lives in AnimRuntimeComponent: dropping the system caches keeps the pose",
    "[anim][ecs]"
) {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const auto MakeConfig = [](const char* Name) {
        runtime::RuntimeConfig Cfg{};
        Cfg.InstanceName = Name;
        Cfg.Mode = runtime::RuntimeMode::Headless;
        Cfg.Graphics = runtime::GraphicsMode::Disabled;
        Cfg.DemoScene = render::DemoSceneKind::WorldScene;
        Cfg.ContentRootDirectory = GetContentDirectory().string();
        Cfg.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
        Cfg.FixedTimestepSeconds = 1.0 / 60.0;
        Cfg.DeterministicClock = true;
        Cfg.WorkerThreads = 1;
        return Cfg;
    };

    runtime::Runtime Reference;
    runtime::Runtime Rebuilt;
    REQUIRE(Reference.Initialize(MakeConfig("plana-anim-carried-reference")));
    REQUIRE(Rebuilt.Initialize(MakeConfig("plana-anim-carried-rebuilt")));

    const auto StartRoll = [](runtime::Runtime& Engine) {
        world::World& WorldRef = Engine.GetWorld();
        const world::EntityId Hero = WorldRef.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        auto* HeroAnim = WorldRef.TryGet<anim::AnimatorComponent>(Hero);
        REQUIRE(HeroAnim != nullptr);
        HeroAnim->LocomotionState = anim::LocomotionAnimState::CustomState;
        HeroAnim->CustomStateName = "Rolling";
        HeroAnim->CurrentTimeSeconds = 0.0f;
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
    const auto* Carried = RebuiltWorld.TryGet<anim::AnimRuntimeComponent>(RebuiltHero);
    REQUIRE(Carried != nullptr);
    CHECK(Carried->StateInitialized);
    CHECK_FALSE(Carried->LocalPoses.empty());

    // The runtime component is visible to inspection but never written to a scene file.
    CHECK(
        RebuiltWorld.SerializeEntity(RebuiltHero, core::FieldFlags::Inspectable)["components"].contains("AnimRuntime")
    );
    CHECK_FALSE(
        RebuiltWorld.SerializeEntity(RebuiltHero, core::FieldFlags::Serializable)["components"].contains("AnimRuntime")
    );

    Rebuilt.GetAnimation().ResetCaches();

    REQUIRE(Reference.StepFrames(20) == 20ULL);
    REQUIRE(Rebuilt.StepFrames(20) == 20ULL);

    const world::EntityId ReferenceHero = Reference.GetWorld().FindEntityByName("VrmHeroine");
    const auto ReferenceMats = Reference.GetAnimation().FindModelSpaceMatrices(ReferenceHero);
    const auto RebuiltMats = Rebuilt.GetAnimation().FindModelSpaceMatrices(RebuiltHero);
    REQUIRE_FALSE(ReferenceMats.empty());
    REQUIRE(ReferenceMats.size() == RebuiltMats.size());
    f32 MaxDiff = 0.0f;
    for (usize Joint = 0; Joint < ReferenceMats.size(); ++Joint) {
        for (int Col = 0; Col < 4; ++Col) {
            for (int Row = 0; Row < 4; ++Row) {
                MaxDiff = std::max(MaxDiff, std::abs(ReferenceMats[Joint][Col][Row] - RebuiltMats[Joint][Col][Row]));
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
    core::Logger::SetConsoleEnabled(PrevConsole);
}
