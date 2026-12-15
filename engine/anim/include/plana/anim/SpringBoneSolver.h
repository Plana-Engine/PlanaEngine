#pragma once

#include <span>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Deterministic global wind field: a travelling gust wave evaluated purely from simulation time and
// world position (no RNG, no wall clock). Force units match VRM `gravityPower`. Calm by default: a world turns wind on
// with its spring_bone tuning (Strength, GustStrength).
struct SpringBoneWindParams {
    core::Vec3 Direction{-1.0f, 0.0f, -0.35f};
    f32 Strength = 0.0f;
    f32 GustStrength = 0.0f;
    f32 GustFrequencyHz = 0.45f;
    f32 SpatialPhasePerM = 1.3f;
};

struct SpringBoneTuningParams {
    static constexpr std::string_view TuningName = "spring_bone";

    bool Enabled = true;

    u32 Substeps = 2;
    u32 MaxCatchUpTicks = 4;
    u32 CollisionIterations = 2;
    // 1024 fits MMD models with many physics bodies (e.g. ~950 spring joints on one MMD dance model).
    u32 MaxJointsPerEntity = 1024;
    f32 ReferenceRateHz = 60.0f;

    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;
    f32 HitRadiusScale = 1.0f;
    f32 SideShareFraction = 0.85f;

    f32 InertiaClampSpeedMps = 15.0f;
    f32 InertiaClampTurnRateDegPerSec = 1500.0f;
    f32 TeleportResetSpeedMps = 120.0f;
    f32 MaxTailSpeedMps = 12.0f;
    f32 AnchorInertiaScale = 0.2f;

    SpringBoneWindParams Wind{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SpringBoneSimJoint {
    u32 JointIndex = 0;
    u32 TailPathBegin = 0;
    u32 TailPathCount = 0;
    i32 AnchorIndex = -1;
    core::Vec3 VirtualTailLocal{0.0f, 0.0f, 0.0f};
    f32 HitRadius = 0.0f;
    f32 Stiffness = 1.0f;
    f32 GravityPower = 0.0f;
    core::Vec3 GravityDirection{0.0f, -1.0f, 0.0f};
    f32 DragForce = 0.5f;
    f32 MaxAngleRad = 0.0f;
    f32 PosePull = 0.0f;
    // A chain rigid all the way down that has colliders: one rod that holds its animated pose and only colliders move
    // (no inertia, forces or swing limit), like an MMD skirt on locked joints that a leg still pushes aside. It
    // returns to the pose at most at MaxTailSpeedMps and never flips over a collider it sits entirely inside.
    bool Locked = false;
    u32 ColliderRefBegin = 0;
    u32 ColliderRefCount = 0;
    u32 ColliderAllowanceBegin = 0;
    u32 DrivenColliderBegin = 0;
    u32 DrivenColliderCount = 0;
    u32 SideBegin = 0;
    u32 SideCount = 0;
};

struct SpringBoneRigNode {
    u32 JointIndex = 0;
    i32 SimJointIndex = -1;  // -1 = forward-kinematics-only descendant of a spring joint
};

struct SpringBoneRigCollider {
    u32 JointIndex = 0;
    bool IsCapsule = false;
    core::Vec3 Offset{0.0f, 0.0f, 0.0f};
    core::Vec3 Tail{0.0f, 0.0f, 0.0f};
    f32 Radius = 0.0f;
};

struct SpringBoneModelCollider {
    core::Vec3 PointA{0.0f, 0.0f, 0.0f};
    core::Vec3 PointB{0.0f, 0.0f, 0.0f};
    f32 Radius = 0.0f;
    bool IsCapsule = false;
};

struct SpringBoneRig {
    bool RigBuilt = false;
    u32 ChainCount = 0;
    u32 JointsOverBudget = 0;
    std::vector<SpringBoneRigNode> Nodes;  // parent-before-child order
    std::vector<SpringBoneSimJoint> SimJoints;
    std::vector<u32> TailPaths;
    std::vector<u32> SideJoints;
    std::vector<u32> AnchorJoints;
    std::vector<SpringBoneRigCollider> Colliders;
    std::vector<u32> ColliderRefs;
    std::vector<u32> DrivenColliders;
    // Per spring joint and collider reference: how deep the joint's tail already sits inside the collider in the
    // bind pose (model units). Only penetration beyond it is pushed out, so a collider that overlaps a chain by
    // design (MMD thigh bodies around a skirt) still stops the leg from going through the skirt.
    std::vector<f32> ColliderAllowances;
};

struct SpringBoneSimState {
    bool SimInitialized = false;
    std::vector<core::Vec3> CurrentTails;
    std::vector<core::Vec3> PreviousTails;
    std::vector<core::Vec3> PreviousJointHeads;
    std::vector<core::Vec3> PreviousRestTails;
    std::vector<SpringBoneModelCollider> PreviousModelColliders;
    std::vector<core::Vec3> PreviousAnchorPositions;
    std::vector<core::Quat> PreviousAnchorRotations;
    std::vector<SpringBoneModelCollider> ModelColliders;
    core::WorldPosition64 PreviousEntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat PreviousEntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};

    u32 LastSubsteps = 0;
    u32 ResetCount = 0;
    u32 LastPenetrations = 0;
    u32 LastAngleClamps = 0;
    f32 LastMaxAngularSpeedRadPerSec = 0.0f;
};

struct SpringBoneStepInput {
    f32 DeltaSec = 0.0f;
    f32 TickSec = 0.0f;
    f64 SimTimeSec = 0.0;

    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 EntityUniformScale = 1.0f;

    f32 WindScale = 1.0f;
    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;
    f32 AnchorInertiaScale = 1.0f;
};

[[nodiscard]] core::Vec3 EvaluateSpringBoneWind(
    const SpringBoneWindParams& Wind,
    f64 SimTimeSec,
    const core::DVec3& WorldPosition
) noexcept;

void BuildSpringBoneRig(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDescription& Description,
    u32 MaxJoints,
    SpringBoneRig& OutRig
);

void PrepareSpringBoneSimulation(const SpringBoneRig& Rig, SpringBoneSimState& Sim);

void ResetSpringBoneSimulation(SpringBoneSimState& Sim) noexcept;

void StepSpringBones(
    const asset::SkeletonAssetData& Skeleton,
    const SpringBoneTuningParams& Tuning,
    const SpringBoneStepInput& Input,
    std::span<const JointLocalTransform> LocalPoses,
    std::span<core::Mat4> ModelSpaceMatrices,
    std::span<core::Mat4> SkinningMatrices,
    const SpringBoneRig& Rig,
    SpringBoneSimState& Sim
) noexcept;

}  // namespace plana::anim
