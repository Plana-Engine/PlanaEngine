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
constexpr f32 SoftContactM = 0.02f;
constexpr f32 MaxSwingRad = 0.45f;
constexpr i32 SolveIterations = 4;

[[nodiscard]] core::Vec3 PushOutM(std::span<const JointCapsule> Body, const core::Vec3& CenterM, f32 RadiusM) {
    f32 DeepestM = -SoftContactM;
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
    for (const JointCapsule& Capsule : Body) {
        const core::Vec3 AlongM = Capsule.EndM - Capsule.StartM;
        const f32 LengthSquared = glm::dot(AlongM, AlongM);
        const f32 Share = LengthSquared > 1e-8f
            ? std::clamp(glm::dot(CenterM - Capsule.StartM, AlongM) / LengthSquared, 0.0f, 1.0f)
            : 0.0f;
        const core::Vec3 FromAxis = CenterM - Capsule.StartM - AlongM * Share;
        const f32 DistanceM = glm::length(FromAxis);
        const f32 DepthM = Capsule.RadiusM + RadiusM - DistanceM;
        if (DepthM > DeepestM && DistanceM > 1e-5f) {
            DeepestM = DepthM;
            Direction = FromAxis / DistanceM;
        }
    }
    const f32 SoftM = DeepestM + SoftContactM;
    return Direction * (DeepestM < SoftContactM ? SoftM * SoftM / (4.0f * SoftContactM) : DeepestM);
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
    for (const asset::BodyShapeDescription& Shape : Avatar.BodyShapes) {
        const i32 JointIndex = Avatar.FindJointIndex(Shape.Bone);
        if (!IsValidJointIndex(JointIndex, JointCount)) {
            continue;
        }
        const auto Joint = static_cast<usize>(JointIndex);
        const bool IsLeftArm = Shape.Bone == HumanoidBoneId::LeftLowerArm || Shape.Bone == HumanoidBoneId::LeftHand;
        const bool IsRightArm = Shape.Bone == HumanoidBoneId::RightLowerArm || Shape.Bone == HumanoidBoneId::RightHand;
        if (!IsLeftArm && !IsRightArm) {
            Rig.Body.push_back({.Joint = Joint, .StartM = Shape.StartM, .EndM = Shape.EndM, .RadiusM = Shape.RadiusM});
            continue;
        }
        std::vector<JointSphere>& Spheres = Rig.Arms[IsLeftArm ? 0 : 1].Spheres;
        const core::Vec3 MiddleM = (Shape.StartM + Shape.EndM) * 0.5f;
        Spheres.push_back({.Joint = Joint, .CenterM = MiddleM, .RadiusM = Shape.RadiusM});
        if (Shape.Bone == HumanoidBoneId::LeftHand || Shape.Bone == HumanoidBoneId::RightHand) {
            Spheres.push_back({.Joint = Joint, .CenterM = Shape.StartM, .RadiusM = Shape.RadiusM});
            Spheres.push_back({.Joint = Joint, .CenterM = Shape.EndM, .RadiusM = Shape.RadiusM});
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
            .RadiusM = Capsule.RadiusM,
        });
    }

    for (const ArmClearanceRig::Arm& Arm : Rig.Arms) {
        const core::Vec3 ShoulderM = Scratch.TargetModelPositionsM[Arm.Shoulder];
        core::Quat Swing{1.0f, 0.0f, 0.0f, 0.0f};
        for (i32 Iteration = 0; Iteration < SolveIterations; ++Iteration) {
            bool Moved = false;
            for (const JointSphere& Sphere : Arm.Spheres) {
                const core::Vec3 ReachM = Swing * (ToModel(Sphere.Joint, Sphere.CenterM) - ShoulderM);
                const core::Vec3 PushM = PushOutM(Body, ShoulderM + ReachM, Sphere.RadiusM);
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
