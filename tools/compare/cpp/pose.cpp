// The corrections of a pose with the C++ engine, on random skeletons, poses and settings. examples/pose.rs makes the
// same input and reads what this program writes.
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "plana/anim/ArmClearance.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/MmdRigSolver.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/anim/TwoBoneIk.h"

using namespace plana;
using namespace plana::anim;
using core::Mat4;
using core::Quat;
using core::Vec3;

namespace {

struct Random {
    u64 State = 0;

    u64 Next() {
        State += 0x9E3779B97F4A7C15ull;
        u64 Z = State;
        Z = (Z ^ (Z >> 30u)) * 0xBF58476D1CE4E5B9ull;
        Z = (Z ^ (Z >> 27u)) * 0x94D049BB133111EBull;
        return Z ^ (Z >> 31u);
    }
    f32 In(f32 Low, f32 High) {
        return Low + (High - Low) * (static_cast<f32>(Next() >> 40u) / 16777216.0f);
    }
    bool OneIn(u64 Count) {
        return Next() % Count == 0u;
    }
    Vec3 Vector(f32 Reach) {
        return Vec3{In(-Reach, Reach), In(-Reach, Reach), In(-Reach, Reach)};
    }
    Quat Turn(f32 Reach) {
        const Vec3 Axis = Vector(Reach);
        return glm::normalize(Quat{1.0f, Axis.x, Axis.y, Axis.z});
    }
};

void WriteNumbers(const char* Label, const std::vector<f32>& Values) {
    std::printf("%s", Label);
    for (const f32 Value : Values) {
        std::printf(" %.9g", static_cast<f64>(Value));
    }
    std::printf("\n");
}

void WriteMatrices(const char* Label, const std::vector<Mat4>& Matrices) {
    std::vector<f32> Values;
    for (const Mat4& Matrix : Matrices) {
        for (glm::length_t Column = 0; Column < 4; ++Column) {
            Values.insert(Values.end(), {Matrix[Column].x, Matrix[Column].y, Matrix[Column].z});
        }
    }
    WriteNumbers(Label, Values);
}

constexpr u32 HairRoot = 24;
constexpr u32 SkirtRoot = 36;
constexpr u32 LeftIk = 54;
constexpr u32 LeftThighCopy = 56;

using Pose = std::vector<JointLocalTransform>;

struct JointPlace {
    i32 Parent;
    Vec3 Offset;
};

asset::SkeletonAssetData MakeSkeleton(Random& Rng) {
    std::vector<JointPlace> Places{
        {-1, {0.0f, 0.95f, 0.0f}},      {0, {0.0f, 0.12f, 0.0f}},     {1, {0.0f, 0.15f, 0.0f}},
        {2, {0.0f, 0.12f, 0.0f}},       {3, {0.0f, 0.12f, 0.0f}},     {4, {0.0f, 0.1f, 0.0f}},
        {5, {-0.03f, 0.06f, -0.07f}},   {5, {0.03f, 0.06f, -0.07f}},  {0, {-0.1f, -0.05f, 0.0f}},
        {8, {0.0f, -0.4f, -0.02f}},     {9, {0.0f, -0.4f, 0.02f}},    {10, {0.0f, -0.07f, -0.13f}},
        {0, {0.1f, -0.05f, 0.0f}},      {12, {0.0f, -0.4f, -0.02f}},  {13, {0.0f, -0.4f, 0.02f}},
        {14, {0.0f, -0.07f, -0.13f}},   {3, {-0.05f, 0.08f, 0.0f}},   {16, {-0.12f, 0.0f, 0.0f}},
        {17, {-0.26f, 0.0f, 0.0f}},     {18, {-0.24f, 0.0f, 0.0f}},   {3, {0.05f, 0.08f, 0.0f}},
        {20, {0.12f, 0.0f, 0.0f}},      {21, {0.26f, 0.0f, 0.0f}},    {22, {0.24f, 0.0f, 0.0f}},
    };
    for (i32 Chain = 0; Chain < 3; ++Chain) {
        Places.push_back({5, {0.07f * static_cast<f32>(Chain - 1), 0.1f, 0.09f}});
        for (i32 Joint = 1; Joint < 4; ++Joint) {
            Places.push_back({static_cast<i32>(Places.size()) - 1, {0.0f, -0.09f, 0.01f}});
        }
    }
    constexpr std::array<std::array<f32, 2>, 6> Around{
        {{0.0f, -1.0f}, {0.87f, -0.5f}, {0.87f, 0.5f}, {0.0f, 1.0f}, {-0.87f, 0.5f}, {-0.87f, -0.5f}}
    };
    for (const auto& [X, Z] : Around) {
        Places.push_back({0, {X * 0.13f, 0.02f, Z * 0.13f}});
        for (i32 Joint = 1; Joint < 3; ++Joint) {
            Places.push_back({static_cast<i32>(Places.size()) - 1, {X * 0.04f, -0.15f, Z * 0.04f}});
        }
    }
    Places.push_back({-1, {-0.1f, 0.1f, 0.0f}});
    Places.push_back({-1, {0.1f, 0.1f, 0.0f}});
    Places.push_back({0, {-0.1f, -0.05f, 0.0f}});
    Places.push_back({56, {0.0f, -0.4f, -0.02f}});

    asset::SkeletonAssetData Skeleton;
    Pose Bind;
    for (usize Index = 0; Index < Places.size(); ++Index) {
        asset::SkeletonJointDescription Joint;
        Joint.Name = "J" + std::to_string(Index);
        Joint.ParentIndex = Places[Index].Parent;
        Joint.BindTranslation = Places[Index].Offset + Rng.Vector(0.01f);
        Joint.BindRotation = Rng.Turn(0.1f);
        Bind.push_back({Joint.BindTranslation, Joint.BindRotation, Joint.BindScale});
        Skeleton.Joints.push_back(Joint);
    }
    std::vector<Mat4> Model;
    ComputeModelMatrices(Skeleton, Bind, Model);
    for (usize Index = 0; Index < Places.size(); ++Index) {
        Skeleton.Joints[Index].InverseBindMatrix = glm::inverse(Model[Index]);
    }
    return Skeleton;
}

Pose RandomPose(const asset::SkeletonAssetData& Skeleton, Random& Rng, f32 Reach) {
    Pose Out;
    for (const asset::SkeletonJointDescription& Joint : Skeleton.Joints) {
        Out.push_back({Joint.BindTranslation, glm::normalize(Joint.BindRotation * Rng.Turn(Reach)), Joint.BindScale});
    }
    return Out;
}

void CompareTwoBoneIk() {
    for (u64 Case = 0; Case < 500; ++Case) {
        Random Rng{Case};
        const asset::SkeletonAssetData Skeleton = MakeSkeleton(Rng);
        Pose Local = RandomPose(Skeleton, Rng, 0.4f);
        std::vector<Mat4> Model;
        ComputeModelMatrices(Skeleton, Local, Model);
        constexpr std::array<i32, 4> Roots{8, 12, 17, 21};
        const i32 Root = Roots[Case % 4u];
        TwoBoneIkTarget Target;
        Target.Enabled = true;
        Target.RootJointIndex = Root;
        Target.MidJointIndex = Root + 1;
        Target.EndJointIndex = Root + 2;
        Target.TargetModelPosition = Vec3{Model[static_cast<usize>(Root) + 2u][3]} + Rng.Vector(0.35f);
        Target.PoleVectorModelDirection = Rng.Vector(1.0f);
        Target.KeepsPosedBend = Rng.OneIn(2);
        if (Target.KeepsPosedBend) {
            // The default, as every caller in the engine leaves it.
            Target.PoleVectorModelDirection = core::Axis::Forward;
        }
        Target.Weight = Rng.OneIn(3) ? Rng.In(0.0f, 1.0f) : 1.0f;
        const u64 End = Rng.Next() % 3u;
        const Quat EndRotation = Rng.Turn(1.0f);
        const Vec3 EndNormal = Rng.Vector(0.5f) + Vec3{0.0f, 1.0f, 0.0f};
        if (End == 1u) {
            Target.EndModelRotation = EndRotation;
        } else if (End == 2u) {
            Target.EndModelNormal = glm::normalize(EndNormal);
        }
        SolveTwoBoneIk(Skeleton, Local, Model, Target);
        WriteMatrices("two_bone_ik.model", Model);
    }
}

void CompareLookAt() {
    for (u64 Case = 0; Case < 300; ++Case) {
        Random Rng{1000 + Case};
        const asset::SkeletonAssetData Skeleton = MakeSkeleton(Rng);
        Pose Local = RandomPose(Skeleton, Rng, 0.2f);
        std::vector<Mat4> Model;
        ComputeModelMatrices(Skeleton, Local, Model);
        LookAtIkTarget Target;
        Target.Enabled = true;
        Target.UpperChestJointIndex = Rng.OneIn(4) ? -1 : 3;
        Target.NeckJointIndex = Rng.OneIn(4) ? -1 : 4;
        Target.HeadJointIndex = 5;
        Target.LeftEyeJointIndex = Rng.OneIn(4) ? -1 : 6;
        Target.RightEyeJointIndex = Rng.OneIn(4) ? -1 : 7;
        Target.TargetModelPosition = Vec3{0.0f, 1.5f, -1.0f} + Rng.Vector(1.5f);
        Target.Weight = Rng.In(0.0f, 1.0f);
        Target.MaxYawRad = Rng.In(0.3f, 1.4f);
        Target.MaxPitchRad = Rng.In(0.3f, 1.0f);
        Target.HasHeadTPoseModelRotation = Rng.OneIn(2);
        Target.HeadTPoseModelRotation = Rng.Turn(0.1f);
        SolveLookAtIk(Skeleton, Local, Model, Target);
        WriteMatrices("look_at.model", Model);
    }
}

asset::HumanoidAvatarData MakeAvatar(Random& Rng) {
    using enum asset::HumanoidBoneId;
    asset::HumanoidAvatarData Avatar;
    constexpr std::array Bones{
        Hips,          Spine,         Chest,      UpperChest, Neck,          Head,          LeftEye,       RightEye,
        LeftUpperLeg,  LeftLowerLeg,  LeftFoot,   LeftToes,   RightUpperLeg, RightLowerLeg, RightFoot,     RightToes,
        LeftShoulder,  LeftUpperArm,  LeftLowerArm, LeftHand, RightShoulder, RightUpperArm, RightLowerArm, RightHand,
    };
    for (usize Joint = 0; Joint < Bones.size(); ++Joint) {
        Avatar.Bones[static_cast<usize>(Bones[Joint])].JointIndex = static_cast<i32>(Joint);
    }
    const auto Shape = [&](asset::HumanoidBoneId Bone, const Vec3& End, f32 RadiusM) {
        const Vec3 StartM = Rng.Vector(0.02f);
        const f32 StartRadiusM = RadiusM * Rng.In(0.8f, 1.2f);
        const f32 EndRadiusM = RadiusM * Rng.In(0.8f, 1.2f);
        const bool FlatEnds = Rng.OneIn(3);
        Avatar.BodyShapes.push_back({Bone, StartM, End, StartRadiusM, EndRadiusM, FlatEnds});
    };
    Shape(Hips, {0.0f, -0.4f, 0.0f}, 0.2f);
    Shape(Chest, {0.0f, 0.2f, 0.0f}, 0.13f);
    Shape(LeftUpperLeg, {0.0f, -0.4f, 0.0f}, 0.08f);
    Shape(RightUpperLeg, {0.0f, -0.4f, 0.0f}, 0.08f);
    Shape(LeftLowerArm, {-0.24f, 0.0f, 0.0f}, 0.04f);
    Shape(RightLowerArm, {0.24f, 0.0f, 0.0f}, 0.04f);
    Shape(LeftHand, {-0.1f, 0.0f, 0.0f}, 0.04f);
    Shape(RightHand, {0.1f, 0.0f, 0.0f}, 0.04f);
    return Avatar;
}

void CompareArmClearance() {
    for (u64 Case = 0; Case < 500; ++Case) {
        Random Rng{2000 + Case};
        const asset::SkeletonAssetData Skeleton = MakeSkeleton(Rng);
        const asset::HumanoidAvatarData Avatar = MakeAvatar(Rng);
        Pose Local = RandomPose(Skeleton, Rng, 0.1f);
        // The arms hang down, across the body.
        Local[17].Rotation = glm::normalize(Quat{1.0f, Rng.In(-0.6f, 0.6f), Rng.In(-0.6f, 0.6f), Rng.In(0.4f, 1.2f)});
        Local[21].Rotation = glm::normalize(Quat{1.0f, Rng.In(-0.6f, 0.6f), Rng.In(-0.6f, 0.6f), Rng.In(-1.2f, -0.4f)});
        std::vector<Mat4> Model;
        ComputeModelMatrices(Skeleton, Local, Model);
        AnimationWorkerScratch Scratch;
        for (const Mat4& Matrix : Model) {
            Scratch.TargetModelPositionsM.push_back(Vec3{Matrix[3]});
            Scratch.TargetModelRotations.push_back(glm::normalize(glm::quat_cast(Matrix)));
            Scratch.TargetModelScales.push_back(Vec3{1.0f, 1.0f, 1.0f});
        }
        KeepArmsOutOfBody(BuildArmClearanceRig(Skeleton, Avatar), Scratch, Local);
        ComputeModelMatrices(Skeleton, Local, Model);
        WriteMatrices("arm_clearance.model", Model);
    }
}

Quat Pitch(f32 HalfTan) {
    return glm::normalize(Quat{1.0f, HalfTan, 0.0f, 0.0f});
}

// A walk of the bind pose: the legs swing, the knees bend, and the hips sway.
Pose WalkingPose(const asset::SkeletonAssetData& Skeleton, f32 Phase, f32 Stride) {
    Pose Out;
    for (const asset::SkeletonJointDescription& Joint : Skeleton.Joints) {
        Out.push_back({Joint.BindTranslation, Joint.BindRotation, Joint.BindScale});
    }
    for (usize Side = 0; Side < 2; ++Side) {
        const f32 Swing = std::sin((Phase + 0.5f * static_cast<f32>(Side)) * 6.2831853f);
        const f32 Lift = std::max(0.0f, std::cos((Phase + 0.5f * static_cast<f32>(Side)) * 6.2831853f));
        const usize Thigh = 8u + 4u * Side;
        Out[Thigh].Rotation = glm::normalize(Pitch(Swing * 0.3f * Stride + Lift * 0.1f * Stride) * Out[Thigh].Rotation);
        Out[Thigh + 1u].Rotation = glm::normalize(Pitch(-Lift * 0.4f * Stride - 0.05f) * Out[Thigh + 1u].Rotation);
        Out[Thigh + 2u].Rotation = glm::normalize(Pitch(Lift * 0.2f * Stride) * Out[Thigh + 2u].Rotation);
    }
    Out[0].Translation.y -= 0.02f * Stride;
    return Out;
}

void WriteFoot(const FootLockFootState& Foot) {
    WriteNumbers("locomotion.foot.flags", {Foot.Locked ? 1.0f : 0.0f, Foot.Settling ? 1.0f : 0.0f});
    WriteNumbers(
        "locomotion.foot.offset_m",
        {Foot.ReleaseOffsetM.x, Foot.ReleaseOffsetM.y, Foot.ReleaseOffsetM.z, Foot.LiftM}
    );
}

void CompareLocomotion() {
    constexpr f32 TickSec = 1.0f / 60.0f;
    for (u64 Case = 0; Case < 60; ++Case) {
        Random Rng{3000 + Case};
        const asset::SkeletonAssetData Skeleton = MakeSkeleton(Rng);
        LocomotionJointIndices Joints{
            .Hips = 0, .Spine = 1, .Chest = 3, .Neck = 4, .LeftUpperArm = 17, .RightUpperArm = 21,
            .LeftThigh = 8, .LeftCalf = 9, .LeftFoot = 10, .LeftToes = 11,
            .RightThigh = 12, .RightCalf = 13, .RightFoot = 14, .RightToes = 15,
        };
        if (Case % 5u == 0u) {
            Joints.LeftToes = -1;
            Joints.RightToes = -1;
        }
        LocomotionAdjustmentState State;
        LocomotionFrameInfo Frame;
        Frame.DeltaSec = TickSec;
        Frame.EntityWorldScale = Vec3{Rng.In(0.8f, 1.2f)};
        Frame.PlaysRecordedGait = Case % 4u == 3u;
        const bool HasClipContacts = Case % 3u == 2u;
        Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
        Vec3 GoalMps{0.0f, 0.0f, 0.0f};
        f32 Yaw = 0.0f;
        f32 YawPerTick = 0.0f;
        f32 Phase = Rng.In(0.0f, 1.0f);
        f32 AirSec = 0.0f;
        for (u32 Tick = 0; Tick < 150; ++Tick) {
            if (Rng.OneIn(30)) {
                const f32 SpeedMps = Rng.OneIn(3) ? 0.0f : Rng.In(0.5f, 6.0f);
                GoalMps = Vec3{Rng.In(-0.3f, 0.3f) * SpeedMps, 0.0f, -SpeedMps};
                YawPerTick = Rng.OneIn(2) ? Rng.In(-0.05f, 0.05f) : 0.0f;
            }
            if (Rng.OneIn(60)) {
                AirSec = 0.4f;
            }
            if (Rng.OneIn(50)) {
                Frame.Crouching = !Frame.Crouching;
            }
            if (Rng.OneIn(40)) {
                ++Frame.PoseJumpCount;
                Phase += 0.4f;
            }
            Yaw += YawPerTick;
            VelocityMps += (GoalMps - VelocityMps) * 0.15f;
            const f32 SpeedMps = std::hypot(VelocityMps.x, VelocityMps.z);
            Frame.EntityWorldRotation = glm::normalize(Quat{1.0f, 0.0f, Yaw * 0.5f, 0.0f});
            const Vec3 Step = Frame.EntityWorldRotation * (VelocityMps * TickSec);
            Frame.Grounded = AirSec <= 0.0f;
            const f32 FallM = Frame.Grounded ? 0.0f : (0.2f - AirSec) * 12.0f * TickSec;
            AirSec -= TickSec;
            Frame.EntityWorldPosition.X += static_cast<f64>(Step.x);
            Frame.EntityWorldPosition.Y -= static_cast<f64>(FallM);
            Frame.EntityWorldPosition.Z += static_cast<f64>(Step.z);
            Phase += SpeedMps * 0.7f * TickSec;
            Frame.FootFloorM = {0.02f * std::sin(Phase), 0.0f};
            Frame.UsesClipContacts = HasClipContacts;
            const f32 Cycle = Phase - std::floor(Phase);
            Frame.ClipContacts = {Cycle > 0.25f && Cycle < 0.75f, !(Cycle > 0.25f && Cycle < 0.75f)};

            const f32 Stride = std::min(1.0f, SpeedMps / 2.0f);
            Pose Local = WalkingPose(Skeleton, Phase, Stride);
            std::vector<Mat4> Model;
            Vec3 MeasuredMps;
            Vec3 AccelerationMps2;
            TrackLocomotionVelocity(Frame, State, MeasuredMps, AccelerationMps2);
            ApplyLocomotionLean(Skeleton, Joints, {}, Frame, MeasuredMps, AccelerationMps2, State, Local);
            ComputeModelMatrices(Skeleton, Local, Model);
            WriteMatrices("locomotion.lean", Model);
            ApplyLandingAbsorption(Skeleton, Joints, {}, Frame, MeasuredMps, State, Local, Model);
            WriteMatrices("locomotion.landing", Model);
            ApplyCrouchPose(Skeleton, Joints, {}, Frame, State, Local, Model);
            WriteMatrices("locomotion.crouch", Model);
            const core::Vec2 ClipMps{0.0f, -std::max(0.2f, SpeedMps * 0.8f)};
            ApplyStrideWarping(Skeleton, Joints, {}, Frame, MeasuredMps, ClipMps, State, Local, Model);
            WriteMatrices("locomotion.stride", Model);
            ApplyFootLock(Skeleton, Joints, {}, Frame, State, Local, Model);
            WriteMatrices("locomotion.foot_lock", Model);
            WriteNumbers("locomotion.velocity", {MeasuredMps.x, MeasuredMps.y, MeasuredMps.z});
            WriteNumbers(
                "locomotion.state",
                {State.LeanRad.x, State.LeanRad.y, State.StrideRatio, State.LandingDropM, State.Crouch,
                 State.PinnedHipsDropM}
            );
            WriteFoot(State.LeftFoot);
            WriteFoot(State.RightFoot);
        }
    }
}

asset::SpringBoneSetDescription MakeSprings(Random& Rng) {
    asset::SpringBoneSetDescription Set;
    const auto Collide = [&](u32 Joint, const Vec3& Offset, const Vec3& Tail, f32 Radius, bool Capsule) {
        asset::SpringBoneColliderDescription Collider;
        Collider.JointName = "J" + std::to_string(Joint);
        Collider.JointIndex = static_cast<i32>(Joint);
        Collider.Shape = Capsule ? asset::SpringBoneColliderShape::Capsule : asset::SpringBoneColliderShape::Sphere;
        Collider.Offset = Offset;
        Collider.Tail = Tail;
        Collider.Radius = Radius;
        Set.Colliders.push_back(Collider);
    };
    Collide(5, {0.0f, 0.08f, 0.0f}, {0.0f, 0.08f, 0.0f}, 0.09f, false);
    Collide(3, {0.0f, 0.0f, 0.0f}, {0.0f, 0.1f, 0.0f}, 0.1f, true);
    Collide(8, {0.0f, 0.0f, 0.0f}, {0.0f, -0.38f, 0.0f}, 0.07f, true);
    Collide(12, {0.0f, 0.0f, 0.0f}, {0.0f, -0.38f, 0.0f}, 0.07f, true);
    Collide(HairRoot + 5u, {0.0f, -0.04f, 0.0f}, {0.0f, -0.04f, 0.0f}, 0.02f, false);
    Set.ColliderGroups.push_back({"head", {0, 1}});
    Set.ColliderGroups.push_back({"legs", {2, 3, 4}});

    const auto AddSpring = [&](u32 FirstJoint, u32 Count, u32 Group, bool HasSides, u32 Chain) {
        asset::SpringBoneSpringDescription Spring;
        Spring.Name = "S" + std::to_string(FirstJoint);
        Spring.ColliderGroupIndices = {Group};
        if (Rng.OneIn(4)) {
            Spring.CenterJointName = "J0";
            Spring.CenterJointIndex = 0;
        }
        Spring.EndTailLocalOffset = Rng.OneIn(2) ? Vec3{0.0f, -0.07f, 0.0f} : Vec3{0.0f, 0.0f, 0.0f};
        const f32 HitRadius = Rng.In(0.0f, 0.03f);
        const f32 Stiffness = Rng.In(0.2f, 3.0f);
        const f32 GravityPower = Rng.In(0.0f, 1.0f);
        const f32 DragForce = Rng.In(0.1f, 0.8f);
        const f32 MaxAngleRad = Rng.OneIn(2) ? Rng.In(0.3f, 1.2f) : 0.0f;
        const f32 PullTowardPose = Rng.OneIn(3) ? Rng.In(0.0f, 0.5f) : 0.0f;
        for (u32 Joint = 0; Joint < Count; ++Joint) {
            asset::SpringBoneJointDescription Description;
            Description.JointName = "J" + std::to_string(FirstJoint + Joint);
            Description.JointIndex = static_cast<i32>(FirstJoint + Joint);
            Description.HitRadius = HitRadius;
            Description.Stiffness = Stiffness;
            Description.GravityPower = GravityPower;
            Description.DragForce = DragForce;
            Description.MaxAngleRad = MaxAngleRad;
            Description.PullTowardPose = PullTowardPose;
            Description.TurnsWithParent = Joint > 0u && Rng.OneIn(8);
            if (HasSides) {
                Description.SideJointNames = {
                    "J" + std::to_string(SkirtRoot + (Chain + 1u) % 6u * 3u + Joint),
                    "J" + std::to_string(SkirtRoot + (Chain + 5u) % 6u * 3u + Joint),
                };
            }
            Spring.Joints.push_back(Description);
        }
        Set.Springs.push_back(Spring);
    };
    for (u32 Chain = 0; Chain < 3; ++Chain) {
        AddSpring(HairRoot + Chain * 4u, 4, 0, false, Chain);
    }
    const bool HasSides = Rng.OneIn(2);
    for (u32 Chain = 0; Chain < 6; ++Chain) {
        AddSpring(SkirtRoot + Chain * 3u, 3, 1, HasSides, Chain);
    }
    return Set;
}

void CompareSpringBones() {
    constexpr f32 TickSec = 1.0f / 60.0f;
    for (u64 Case = 0; Case < 80; ++Case) {
        Random Rng{4000 + Case};
        const asset::SkeletonAssetData Skeleton = MakeSkeleton(Rng);
        const asset::SpringBoneSetDescription Set = MakeSprings(Rng);
        SpringBoneRig Rig;
        BuildSpringBoneRig(Skeleton, Set, Case % 10u == 0u ? 20u : 1024u, Rig);
        WriteNumbers(
            "spring_bone.rig",
            {static_cast<f32>(Rig.ChainCount), static_cast<f32>(Rig.JointsOverBudget),
             static_cast<f32>(Rig.SimJoints.size()), static_cast<f32>(Rig.Nodes.size()),
             static_cast<f32>(Rig.AnchorJoints.size()), static_cast<f32>(Rig.NearBodies.size()),
             static_cast<f32>(Rig.DrivenColliders.size()), static_cast<f32>(Rig.ColliderRefs.size())}
        );
        WriteNumbers("spring_bone.allowances", Rig.ColliderAllowances);
        SpringBoneTuningParams Tuning;
        Tuning.Substeps = 1u + static_cast<u32>(Rng.Next() % 3u);
        Tuning.Wind.Strength = Rng.OneIn(2) ? Rng.In(0.0f, 2.0f) : 0.0f;
        Tuning.Wind.GustStrength = Rng.In(0.0f, 1.0f);
        SpringBoneSimState Sim;
        PrepareSpringBoneSimulation(Rig, Sim);
        SpringBoneStepInput Input;
        Input.TickSec = TickSec;
        Input.EntityUniformScale = Rng.In(0.8f, 1.3f);
        Input.AnchorInertiaScale = Rng.In(0.0f, 1.0f);
        const f32 SpeedMps = Rng.In(0.0f, 5.0f);
        const f32 YawPerTick = Rng.In(-0.08f, 0.08f);
        f32 Yaw = 0.0f;
        f32 Phase = 0.0f;
        for (u32 Tick = 0; Tick < 90; ++Tick) {
            Input.DeltaSec = Rng.OneIn(20) ? TickSec * 3.0f : TickSec;
            Input.SimTimeSec = static_cast<f64>(Tick) / 60.0;
            const bool Moves = Tick / 30u != 1u;
            Yaw += Moves ? YawPerTick : 0.0f;
            Phase += Moves ? 0.03f : 0.0f;
            Input.EntityWorldRotation = glm::normalize(Quat{1.0f, 0.0f, Yaw * 0.5f, 0.0f});
            const Vec3 Step = Input.EntityWorldRotation * Vec3{0.0f, 0.0f, Moves ? -SpeedMps * TickSec : 0.0f};
            Input.EntityWorldPosition.X += static_cast<f64>(Step.x);
            Input.EntityWorldPosition.Z += static_cast<f64>(Step.z);
            const Pose Local = WalkingPose(Skeleton, Phase, 1.0f);
            std::vector<Mat4> Model;
            std::vector<Mat4> Skinning;
            ComputeModelAndSkinningMatrices(Skeleton, Local, Model, Skinning);
            StepSpringBones(Skeleton, Tuning, Input, Local, Model, Skinning, Rig, Sim);
            WriteMatrices("spring_bone.model", Model);
            WriteMatrices("spring_bone.skinning", Skinning);
            WriteNumbers(
                "spring_bone.counts",
                {static_cast<f32>(Sim.LastSubsteps), static_cast<f32>(Sim.ResetCount),
                 static_cast<f32>(Sim.LastPenetrations), static_cast<f32>(Sim.LastAngleClamps)}
            );
        }
    }
}

void CompareMmdRig() {
    MmdSolveScratch Scratch;
    for (u64 Case = 0; Case < 500; ++Case) {
        Random Rng{5000 + Case};
        asset::SkeletonAssetData Skeleton = MakeSkeleton(Rng);
        asset::MmdRigData& Rig = Skeleton.MmdRig;
        for (u32 Joint = 0; Joint < Skeleton.Joints.size(); ++Joint) {
            Rig.EvaluationOrder.push_back(Joint);
        }
        for (u32 Side = 0; Side < 2; ++Side) {
            const u32 Thigh = 8u + 4u * Side;
            asset::MmdIkChainDescription Chain;
            Chain.IkJoint = LeftIk + Side;
            Chain.EffectorJoint = Thigh + 2u;
            Chain.LoopCount = 5u + static_cast<u32>(Rng.Next() % 40u);
            Chain.LimitAngle = Rng.In(0.2f, 2.5f);
            const u64 Limit = Rng.Next() % 3u;
            asset::MmdIkLinkDescription Knee{.Joint = Thigh + 1u};
            if (Limit == 1u) {
                Knee.HasLimit = true;
                Knee.LimitMin = Vec3{-3.1415927f, 0.0f, 0.0f};
                Knee.LimitMax = Vec3{-0.008726646f, 0.0f, 0.0f};
            } else if (Limit == 2u) {
                Knee.HasLimit = true;
                Knee.LimitMin = Vec3{-2.0f, -0.2f, -0.3f};
                Knee.LimitMax = Vec3{0.1f, 0.2f, 0.3f};
            }
            Chain.Links = {Knee, {.Joint = Thigh}};
            Rig.IkChains.push_back(Chain);
        }
        const f32 Ratio = Rng.In(-1.0f, 1.5f);
        const bool MovesToo = Rng.OneIn(2);
        const bool Local = Rng.OneIn(3);
        Rig.Appends.push_back(
            {.Joint = LeftThighCopy, .Source = 8, .Ratio = Ratio, .Rotation = true, .Translation = MovesToo,
             .Local = Local}
        );
        Rig.Appends.push_back({.Joint = LeftThighCopy + 1u, .Source = 9, .Ratio = 1.0f, .Rotation = true});
        Rig.Appends.push_back({.Joint = 7, .Source = 6, .Ratio = Ratio, .Rotation = true});

        Pose Local2 = RandomPose(Skeleton, Rng, 0.1f);
        Local2[8].Translation += Rng.Vector(0.03f);
        Local2[LeftIk].Translation += Vec3{0.0f, 0.15f, 0.0f} + Rng.Vector(0.2f);
        Local2[LeftIk + 1u].Translation += Vec3{0.0f, 0.15f, 0.0f} + Rng.Vector(0.2f);
        const std::array<u8, 2> Enabled{1, Rng.OneIn(5) ? u8{0} : u8{1}};
        const std::vector<u32> Skipped = Rng.OneIn(4) ? std::vector<u32>{2} : std::vector<u32>{};
        MmdSolveStats Stats;
        SolveMmdRig(Skeleton, Enabled, Skipped, Local2, Scratch, &Stats);
        std::vector<Mat4> Model;
        ComputeModelMatrices(Skeleton, Local2, Model);
        WriteMatrices("mmd.model", Model);
        WriteNumbers(
            "mmd.counts",
            {static_cast<f32>(Stats.IkChainsSolved), static_cast<f32>(Stats.IkChainsDisabled),
             static_cast<f32>(Stats.AppendsApplied)}
        );
        WriteNumbers("mmd.error_m", {Stats.MaxIkErrorM});
    }
}

}  // namespace

int main() {
    CompareTwoBoneIk();
    CompareLookAt();
    CompareArmClearance();
    CompareLocomotion();
    CompareSpringBones();
    CompareMmdRig();
}
