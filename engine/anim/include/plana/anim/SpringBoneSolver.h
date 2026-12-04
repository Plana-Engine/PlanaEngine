#pragma once

#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"

namespace plana::anim {

// Deterministic global wind field: a travelling gust wave evaluated purely from simulation time and
// world position (no RNG, no wall clock). Force units match VRM `gravityPower`.
struct SpringBoneWindParams {
    core::Vec3 Direction{1.0f, 0.0f, 0.35f};
    f32 Strength = 0.12f;
    f32 GustAmplitude = 0.18f;
    f32 GustFrequencyHz = 0.45f;
    f32 SpatialPhasePerMeter = 1.3f;
};

// Global SpringBone balance (`engine://config/humanoid_springbone.springbone.json`, tuning domain "springbone").
struct SpringBoneTuningParams {
    bool Enabled = true;

    u32 Substeps = 2;
    u32 MaxCatchUpTicks = 4;
    u32 CollisionIterations = 2;
    // 1024 fits MMD models with many physics bodies (e.g. ~950 spring joints on one Stage 1 model).
    u32 MaxJointsPerEntity = 1024;
    f32 ReferenceRateHz = 60.0f;

    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;
    f32 HitRadiusScale = 1.0f;
    // Share of the swing difference to its side neighbors a linked strand closes per reference-rate step.
    f32 SideShare = 0.85f;

    // Per fixed tick: character root motion beyond these limits is carried by the spring state instead
    // of turning into inertia; beyond the teleport distance the simulation snaps back to the rest pose.
    f32 InertiaClampDistanceM = 0.25f;
    f32 InertiaClampAngleDeg = 25.0f;
    f32 TeleportResetDistanceM = 2.0f;
    f32 MaxTailSpeedMps = 12.0f;
    // Fraction of a chain anchor's animated motion that turns into swing (KawaiiPhysics' 1 - WorldDamping). The
    // anchor is the nearest unsimulated ancestor of the chain (the head for hair, the hips for a skirt); the rest of
    // its motion carries the chain along rigidly. 1 = the chain lags behind all body motion, 0 = it rides along.
    f32 AnchorInertiaScale = 0.2f;

    SpringBoneWindParams Wind{};
};

// Declarative live-tuned SpringBone store (.springbone.json) supporting Hot Reload & Agent `tuning.patch`.
class SpringBoneTuningStore {
public:
    SpringBoneTuningStore() = default;

    [[nodiscard]] bool LoadFromFile(const platform::VirtualFileSystem& Vfs, std::string_view LogicalPath);
    [[nodiscard]] bool LoadFromJsonString(std::string_view JsonText);
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& Root, std::string& OutError);
    [[nodiscard]] bool SaveToFile(platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) const;

    // RFC 7386 merge-patch against the current values; rejected atomically on any invalid field.
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& Patch, std::string& OutError);

    void ResetDefaults();
    void SetParams(const SpringBoneTuningParams& NewParams);
    [[nodiscard]] const SpringBoneTuningParams& GetParams() const noexcept {
        return Params;
    }
    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    SpringBoneTuningParams Params{};
    u64 Revision = 1;
};

struct SpringBoneSimJoint {
    u32 JointIndex = 0;
    // The tail is VirtualTailLocal in the frame of the last joint on the tail path (SpringBoneRig::TailPaths), a
    // run of descendants from the direct child down: one joint for an ordinary chain link, several when rigid
    // joints sit between this joint and the next swinging one, none for a virtual tail in this joint's own frame.
    u32 TailPathBegin = 0;
    u32 TailPathCount = 0;
    // Index into SpringBoneRig::AnchorJoints of this joint's chain anchor; -1 = the chain starts at a root joint.
    i32 AnchorIndex = -1;
    core::Vec3 VirtualTailLocal{0.0f, 0.0f, 0.0f};
    f32 HitRadius = 0.0f;
    f32 Stiffness = 1.0f;
    f32 GravityPower = 0.0f;
    core::Vec3 GravityDirection{0.0f, -1.0f, 0.0f};
    f32 DragForce = 0.5f;
    // Largest swing away from the animated rest direction (radians); 0 = unlimited.
    f32 MaxAngleRad = 0.0f;
    // Share of the way back to the animated pose closed per reference-rate step (asset::SpringBoneJointDescription).
    f32 PosePull = 0.0f;
    // A chain rigid all the way down that has colliders: one rod that holds its animated pose and only colliders move
    // (no inertia, forces or swing limit), like an MMD skirt on locked joints that a leg still pushes aside. It
    // returns to the pose at most at MaxTailSpeedMps and never flips over a collider it sits entirely inside.
    bool Locked = false;
    u32 ColliderRefBegin = 0;
    u32 ColliderRefCount = 0;
    // First of ColliderRefCount entries in SpringBoneRig::ColliderAllowances.
    u32 ColliderAllowanceBegin = 0;
    // Colliders whose bone this joint moves (itself or a forward-kinematics-only descendant), as a range in
    // SpringBoneRig::DrivenColliders: re-posed from the solved swing right after this joint, so chains solved later
    // collide with where they actually are (a coat over a skirt that the legs pushed out).
    u32 DrivenColliderBegin = 0;
    u32 DrivenColliderCount = 0;
    // Same-height joints of the neighboring strands, as a range in SpringBoneRig::SideJoints (sim joint indices). A
    // linked joint swings with them, and colliders win over its swing limit: the limit only bounds free swing.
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

// Per-entity SpringBone rig: a cache rebuilt from the cooked avatar description (immutable until the avatar /
// skeleton / joint budget changes). Lives in the AnimationSystem private per-entity table.
struct SpringBoneRig {
    bool RigBuilt = false;
    u32 ChainCount = 0;
    // Swinging joints left out because the per-entity joint budget ran out. Non-zero means the model needs a larger
    // solver.max_joints_per_entity; AnimationSystem warns and reports it in Inspect().
    u32 JointsOverBudget = 0;
    std::vector<SpringBoneRigNode> Nodes;  // parent-before-child order
    std::vector<SpringBoneSimJoint> SimJoints;
    std::vector<u32> TailPaths;
    std::vector<u32> SideJoints;
    // Skeleton joints the chains ride on (never simulated themselves, so their matrices stay the animated pose).
    std::vector<u32> AnchorJoints;
    std::vector<SpringBoneRigCollider> Colliders;
    std::vector<u32> ColliderRefs;
    std::vector<u32> DrivenColliders;
    // Per spring joint and collider reference: how deep the joint's tail already sits inside the collider in the
    // bind pose (model units). Only penetration beyond it is pushed out, so a collider that overlaps a chain by
    // design (MMD thigh bodies around a skirt) still stops the leg from going through the skirt.
    std::vector<f32> ColliderAllowances;
};

// Per-entity Verlet state (character model space): carried from tick to tick, so it lives in the entity's
// AnimationRuntimeComponent. PrepareSpringBoneSimulation sizes its buffers for a rig, so StepSpringBones never
// allocates.
struct SpringBoneSimState {
    bool SimInitialized = false;
    std::vector<core::Vec3> CurrentTails;
    std::vector<core::Vec3> PreviousTails;
    // Animated joint head / rest tail of every spring joint and the posed colliders at the end of the last
    // committed tick. Substeps move these toward the new tick's pose instead of jumping there in the first
    // substep, which would turn one tick of bone motion into one substep of tail velocity.
    std::vector<core::Vec3> PreviousJointHeads;
    std::vector<core::Vec3> PreviousRestTails;
    std::vector<SpringBoneModelCollider> PreviousModelColliders;
    // Animated anchor joint pose (model space) at the end of the last committed tick, per SpringBoneRig::AnchorJoints.
    std::vector<core::Vec3> PreviousAnchorPositions;
    std::vector<core::Quat> PreviousAnchorRotations;
    // Per-step scratch (colliders posed in model space), sized with the tails.
    std::vector<SpringBoneModelCollider> ModelColliders;
    core::WorldPosition64 PreviousEntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat PreviousEntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};

    // Telemetry.
    u32 LastSubsteps = 0;
    u32 ResetCount = 0;
    // Quality counters of the last committed evaluation (all substeps, all joints): tails pushed out of a
    // collider, tails clamped back to their MaxAngleRad cone, and the fastest tail swing seen.
    u32 LastPenetrations = 0;
    u32 LastAngleClamps = 0;
    f32 LastMaxAngularSpeedRadPerSec = 0.0f;
};

struct SpringBoneStepInput {
    // Simulated time for this evaluation (several fixed ticks when anim LOD throttling skipped some).
    f32 DeltaSec = 0.0f;
    // One fixed simulation tick; <= 0 falls back to DeltaSec.
    f32 TickSec = 0.0f;
    f64 SimTimeSec = 0.0;

    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 EntityUniformScale = 1.0f;

    // Per-entity multipliers (SpringBoneComponent).
    f32 WindScale = 1.0f;
    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;
    f32 AnchorInertiaScale = 1.0f;
};

// World-space wind force at a world position / simulation time.
[[nodiscard]] core::Vec3 EvaluateSpringBoneWind(
    const SpringBoneWindParams& Wind,
    f64 SimTimeSec,
    const core::DVec3& WorldPosition
) noexcept;

// (Re)builds the rig from the cooked avatar description; joints beyond MaxJoints are not simulated.
void BuildSpringBoneRig(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDescription& Description,
    u32 MaxJoints,
    SpringBoneRig& OutRig
);

// Sizes the simulation buffers for Rig. A state that already matches the rig is kept as is (a rebuilt rig
// cache resumes the same swing); a mismatch restarts the simulation from the animated rest pose.
void PrepareSpringBoneSimulation(const SpringBoneRig& Rig, SpringBoneSimState& Sim);

// Forgets the Verlet state so the next step restarts from the animated rest pose.
void ResetSpringBoneSimulation(SpringBoneSimState& Sim) noexcept;

// Runs the fixed-substep Verlet solver on top of an already evaluated pose: LocalPoses stay untouched
// (they remain the animated rest reference); ModelSpaceMatrices / SkinningMatrices of spring joints and
// their descendants are overwritten. Deterministic and allocation-free (call PrepareSpringBoneSimulation first).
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
