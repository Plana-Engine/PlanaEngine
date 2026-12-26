#include "plana/anim/ArmClearance.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <utility>
#include <vector>

namespace plana::anim {

namespace {

// The push starts this far from a body shape and grows smoothly, so an arm that swings past it does not jerk.
constexpr f32 SoftContactM = 0.04f;
constexpr f32 MaxSwingRad = 0.45f;
constexpr i32 SolveIterations = 4;
// Keeps a hand that swings past the middle of the body on its own side.
constexpr f32 OwnSideBiasM = 0.15f;
// How far a flat end bulges, as a share of its radius.
constexpr f32 FlatEndBulgeRatio = 0.35f;

[[nodiscard]] f32 DepthM(const JointCapsule& Capsule, const core::Vec3& PointM) {
    const core::Vec3 AlongM = Capsule.EndM - Capsule.StartM;
    const f32 LengthSquared = glm::dot(AlongM, AlongM);
    const f32 LineShare = LengthSquared > 1e-8f ? glm::dot(PointM - Capsule.StartM, AlongM) / LengthSquared : 0.0f;
    const f32 Share = std::clamp(LineShare, 0.0f, 1.0f);
    const core::Vec3 FromLine = PointM - Capsule.StartM - AlongM * LineShare;
    const core::Vec3 PastEnd = AlongM * ((LineShare - Share) * (Capsule.FlatEnds ? 1.0f / FlatEndBulgeRatio : 1.0f));
    return glm::mix(Capsule.StartRadiusM, Capsule.EndRadiusM, Share) - glm::length(FromLine + PastEnd);
}

// How far a sphere has to move along a direction to leave the body.
[[nodiscard]] f32 PushOutM(
    std::span<const JointCapsule> Body,
    const core::Vec3& CenterM,
    f32 RadiusM,
    f32 SoftnessM,
    const core::Vec3& Direction
) {
    f32 MovedM = 0.0f;
    for (i32 Step = 0; Step < SolveIterations; ++Step) {
        f32 DeepestM = 0.0f;
        for (const JointCapsule& Capsule : Body) {
            DeepestM = std::max(DeepestM, DepthM(Capsule, CenterM + Direction * MovedM) + RadiusM + SoftnessM);
        }
        MovedM += DeepestM;
    }
    return MovedM < 2.0f * SoftnessM ? MovedM * MovedM / (4.0f * SoftnessM) : MovedM - SoftnessM;
}

[[nodiscard]] core::Quat TurnBetween(const core::Vec3& From, const core::Vec3& To) {
    const f32 Lengths = std::sqrt(glm::dot(From, From) * glm::dot(To, To));
    return glm::normalize(core::Quat{Lengths + glm::dot(From, To), glm::cross(From, To)});
}

[[nodiscard]] core::Quat LimitSwing(const core::Quat& Swing) {
    constexpr f32 FreeRad = MaxSwingRad * 0.5f;
    const f32 AngleRad = glm::angle(Swing);
    if (AngleRad <= FreeRad) {
        return Swing;
    }
    const f32 LimitedRad =
        FreeRad + (MaxSwingRad - FreeRad) * std::tanh((AngleRad - FreeRad) / (MaxSwingRad - FreeRad));
    return glm::angleAxis(LimitedRad, glm::axis(Swing));
}

}  // namespace

ArmClearanceRig BuildArmClearanceRig(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar
) {
    using asset::HumanoidBoneId;
    ArmClearanceRig Rig;
    const usize JointCount = Skeleton.Joints.size();
    const std::array Shoulders{HumanoidBoneId::LeftUpperArm, HumanoidBoneId::RightUpperArm};
    for (usize Side = 0; Side < Shoulders.size(); ++Side) {
        const i32 Shoulder = Avatar.FindJointIndex(Shoulders[Side]);
        if (!IsValidJointIndex(Shoulder, JointCount)) {
            return {};
        }
        Rig.Arms[Side].Shoulder = static_cast<usize>(Shoulder);
    }
    const i32 Hips = Avatar.FindJointIndex(HumanoidBoneId::Hips);
    if (!IsValidJointIndex(Hips, JointCount)) {
        return {};
    }
    Rig.Hips = static_cast<usize>(Hips);
    for (const asset::BodyShapeDescription& Shape : Avatar.BodyShapes) {
        const i32 JointIndex = Avatar.FindJointIndex(Shape.Bone);
        if (!IsValidJointIndex(JointIndex, JointCount)) {
            continue;
        }
        const auto Joint = static_cast<usize>(JointIndex);
        const bool IsLeftArm = Shape.Bone == HumanoidBoneId::LeftLowerArm || Shape.Bone == HumanoidBoneId::LeftHand;
        const bool IsRightArm = Shape.Bone == HumanoidBoneId::RightLowerArm || Shape.Bone == HumanoidBoneId::RightHand;
        if (!IsLeftArm && !IsRightArm) {
            Rig.Body.push_back({
                .Joint = Joint,
                .StartM = Shape.StartM,
                .EndM = Shape.EndM,
                .StartRadiusM = Shape.StartRadiusM,
                .EndRadiusM = Shape.EndRadiusM,
                .FlatEnds = Shape.FlatEnds,
            });
            continue;
        }
        std::vector<JointSphere>& Spheres = Rig.Arms[IsLeftArm ? 0 : 1].Spheres;
        const core::Vec3 MiddleM = (Shape.StartM + Shape.EndM) * 0.5f;
        const bool IsHand = Shape.Bone == HumanoidBoneId::LeftHand || Shape.Bone == HumanoidBoneId::RightHand;
        // A sleeve gives way to the clothes it rests on, so only the middle of a forearm stays outside the body.
        const f32 MiddleRadiusM = IsHand ? (Shape.StartRadiusM + Shape.EndRadiusM) * 0.5f : 0.0f;
        Spheres.push_back({.Joint = Joint, .CenterM = MiddleM, .RadiusM = MiddleRadiusM});
        if (IsHand) {
            Spheres.push_back({.Joint = Joint, .CenterM = Shape.StartM, .RadiusM = Shape.StartRadiusM});
            Spheres.push_back({.Joint = Joint, .CenterM = Shape.EndM, .RadiusM = Shape.EndRadiusM});
        }
    }
    return Rig;
}

void KeepArmsOutOfBody(
    const ArmClearanceRig& Rig,
    AnimationWorkerScratch& Scratch,
    std::span<JointLocalTransform> InOutLocalPoses
) {
    if (Rig.Body.empty()) {
        return;
    }
    const auto ToModel = [&](usize Joint, const core::Vec3& LocalM) {
        return Scratch.TargetModelPositionsM[Joint] +
            Scratch.TargetModelRotations[Joint] * (Scratch.TargetModelScales[Joint] * LocalM);
    };
    std::vector<JointCapsule>& Body = Scratch.TargetModelBody;
    Body.clear();
    for (const JointCapsule& Capsule : Rig.Body) {
        Body.push_back({
            .Joint = Capsule.Joint,
            .StartM = ToModel(Capsule.Joint, Capsule.StartM),
            .EndM = ToModel(Capsule.Joint, Capsule.EndM),
            .StartRadiusM = Capsule.StartRadiusM,
            .EndRadiusM = Capsule.EndRadiusM,
            .FlatEnds = Capsule.FlatEnds,
        });
    }

    // Every push leads away from the line through the middle of the body. Its direction does not depend on the shape
    // the arm is in, so it cannot flip from one frame to the next.
    const core::Vec3& HipsM = Scratch.TargetModelPositionsM[Rig.Hips];
    const std::array ShouldersM{
        Scratch.TargetModelPositionsM[Rig.Arms[0].Shoulder],
        Scratch.TargetModelPositionsM[Rig.Arms[1].Shoulder],
    };
    const core::Vec3 Up = glm::normalize((ShouldersM[0] + ShouldersM[1]) * 0.5f - HipsM);
    for (usize Side = 0; Side < Rig.Arms.size(); ++Side) {
        const ArmClearanceRig::Arm& Arm = Rig.Arms[Side];
        const core::Vec3& ShoulderM = ShouldersM[Side];
        const core::Vec3 ToOwnSide = glm::normalize(ShoulderM - ShouldersM[1 - Side]);
        core::Quat Swing{1.0f, 0.0f, 0.0f, 0.0f};
        for (i32 Iteration = 0; Iteration < SolveIterations; ++Iteration) {
            // Soft pushes in every round would add up to a wide gap.
            const f32 SoftnessM = Iteration == 0 ? SoftContactM : 0.0f;
            bool Moved = false;
            for (const JointSphere& Sphere : Arm.Spheres) {
                const core::Vec3 ReachM = Swing * (ToModel(Sphere.Joint, Sphere.CenterM) - ShoulderM);
                const core::Vec3 CenterM = ShoulderM + ReachM;
                const core::Vec3 FromHipsM = CenterM - HipsM;
                const core::Vec3 Direction =
                    glm::normalize(FromHipsM - Up * glm::dot(FromHipsM, Up) + ToOwnSide * OwnSideBiasM);
                const core::Vec3 PushM = Direction * PushOutM(Body, CenterM, Sphere.RadiusM, SoftnessM, Direction);
                if (glm::dot(PushM, PushM) < 1e-8f || glm::dot(ReachM, ReachM) < 1e-6f) {
                    continue;
                }
                Swing = glm::normalize(TurnBetween(ReachM, ReachM + PushM) * Swing);
                Moved = true;
            }
            if (!Moved) {
                break;
            }
        }
        if (std::abs(Swing.w) >= 1.0f - 1e-7f) {
            continue;
        }
        const core::Quat& ModelRotation = Scratch.TargetModelRotations[Arm.Shoulder];
        core::Quat& LocalRotation = InOutLocalPoses[Arm.Shoulder].Rotation;
        LocalRotation = glm::normalize(LocalRotation * glm::inverse(ModelRotation) * LimitSwing(Swing) * ModelRotation);
    }
}

}  // namespace plana::anim
