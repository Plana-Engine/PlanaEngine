#include "plana/anim/FootPlacement.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "plana/asset/HumanoidTypes.h"
#include "plana/world/Components.h"

namespace plana::anim {

namespace {

struct FootGround {
    bool Hit = false;
    f32 DeltaY = 0.0f;
    core::Vec3 ModelNormal{0.0f, 1.0f, 0.0f};
};

// Where both feet are in the animated pose, flattened onto the model's ground plane.
struct FootPositions {
    core::Vec3 LeftXz{0.10f, 0.0f, 0.0f};
    core::Vec3 RightXz{-0.10f, 0.0f, 0.0f};
};

[[nodiscard]] FootPositions FindAnimatedFeet(const FootPlacementPose& Pose) {
    FootPositions Feet{};
    if (Pose.Avatar == nullptr || Pose.ModelMatrices.empty()) {
        return Feet;
    }
    const auto FootXz = [&](asset::HumanoidBoneId Bone, core::Vec3& OutXz) {
        const i32 Index = Pose.Avatar->FindJointIndex(Bone);
        if (Index >= 0 && std::cmp_less(Index, Pose.ModelMatrices.size())) {
            const core::Mat4& Matrix = Pose.ModelMatrices[static_cast<usize>(Index)];
            OutXz = core::Vec3{Matrix[3].x, 0.0f, Matrix[3].z};
        }
    };
    FootXz(asset::HumanoidBoneId::LeftFoot, Feet.LeftXz);
    FootXz(asset::HumanoidBoneId::RightFoot, Feet.RightXz);
    return Feet;
}

// The ground under a point of the model's ground plane, as a height above the entity and a model-space normal.
[[nodiscard]] FootGround ProbeFootGround(
    const FootPlacementComponent& Foot,
    const world::TransformComponent& Transform,
    const FootGroundProbe& ProbeGround,
    const core::Vec3& FootModelXz
) {
    const core::WorldPosition64 Origin =
        Transform.TransformPoint(FootModelXz).Translated(core::Vec3{0.0f, Foot.RayUpMarginM, 0.0f});
    const FootGroundHit Hit = ProbeGround(Origin, static_cast<f64>(Foot.RayUpMarginM + Foot.RayDownMarginM));
    if (!Hit.Hit) {
        return FootGround{};
    }
    const core::Vec3 LocalNormal = glm::inverse(Transform.Rotation) * Hit.Normal;
    const f32 NLength = glm::length(LocalNormal);
    return FootGround{
        .Hit = true,
        .DeltaY = static_cast<f32>(Hit.Position.Y - Transform.Position.Y),
        .ModelNormal = (NLength > 1e-4f) ? (LocalNormal / NLength) : core::Vec3{0.0f, 1.0f, 0.0f},
    };
}

// On flat ground, a step up just ahead of the toes (or where the swinging foot is heading) raises the foot onto it.
void RaiseToToes(
    const FootPlacementComponent& Foot,
    const FootPlacementPose& Pose,
    const FootPlacementRuntimeComponent& FootRun,
    const FootGroundProbe& ProbeGround,
    f32 StepDeltaSec,
    const core::Vec3& FootModelXz,
    const core::Vec3& PreviousFootModel,
    FootGround& InOutGround
) {
    constexpr f32 ToeAheadM = 0.15f;
    constexpr f32 SwingLookaheadSec = 0.12f;
    constexpr f32 MaxSwingAheadM = 0.45f;
    constexpr f32 FlatNormal = 0.98f;
    if (InOutGround.ModelNormal.y <= FlatNormal) {
        return;
    }
    core::Vec3 SwingAheadM{0.0f};
    if (FootRun.Active) {
        const core::Vec3 TravelMps{Pose.Input->LocalMoveVelocityMps.x, 0.0f, Pose.Input->LocalMoveVelocityMps.y};
        const core::Vec3 FootMps = TravelMps + ((FootModelXz - PreviousFootModel) / StepDeltaSec);
        SwingAheadM = core::Vec3{FootMps.x, 0.0f, FootMps.z} * SwingLookaheadSec;
        SwingAheadM *= std::min(1.0f, MaxSwingAheadM / std::max(glm::length(SwingAheadM), 1e-4f));
    }
    const core::Vec3 ToeModelXz = FootModelXz + core::Axis::Forward * ToeAheadM;
    for (const core::Vec3& ProbeXz : {ToeModelXz, ToeModelXz + SwingAheadM}) {
        const FootGround Toe = ProbeFootGround(Foot, Pose.Transform, ProbeGround, ProbeXz);
        if (Toe.Hit && Toe.ModelNormal.y > FlatNormal && Toe.DeltaY < Foot.RayUpMarginM - 0.01f) {
            InOutGround.DeltaY = std::max(InOutGround.DeltaY, Toe.DeltaY);
        }
    }
}

void BlendOutFootPlacement(
    const FootPlacementComponent& Foot,
    f32 StepDeltaSec,
    FootPlacementRuntimeComponent& FootRun
) {
    const f32 DecayAlpha = std::min(1.0f, StepDeltaSec * Foot.BlendOutPerSec);
    FootRun.Weight = glm::mix(FootRun.Weight, 0.0f, DecayAlpha);
    FootRun.PelvisHeightOffsetM = glm::mix(FootRun.PelvisHeightOffsetM, 0.0f, DecayAlpha);
    if (FootRun.Weight < 1e-3f) {
        FootRun.Active = false;
    }
}

}  // namespace

void UpdateFootPlacement(
    const FootPlacementComponent& Foot,
    const FootPlacementPose& Pose,
    f32 StepDeltaSec,
    const FootGroundProbe& ProbeGround,
    FootPlacementRuntimeComponent& FootRun
) {
    const bool GroundedEligible = Foot.Enabled && Pose.Input != nullptr && Pose.Input->OnGround &&
        Pose.Input->LocomotionSpeedMps < Foot.MaxSpeedMps;
    if (!GroundedEligible) {
        BlendOutFootPlacement(Foot, StepDeltaSec, FootRun);
        return;
    }

    const FootPositions Feet = FindAnimatedFeet(Pose);
    FootGround Left = ProbeFootGround(Foot, Pose.Transform, ProbeGround, Feet.LeftXz);
    FootGround Right = ProbeFootGround(Foot, Pose.Transform, ProbeGround, Feet.RightXz);
    RaiseToToes(Foot, Pose, FootRun, ProbeGround, StepDeltaSec, Feet.LeftXz, FootRun.LeftFootTargetModelM, Left);
    RaiseToToes(Foot, Pose, FootRun, ProbeGround, StepDeltaSec, Feet.RightXz, FootRun.RightFootTargetModelM, Right);

    if (!Left.Hit && !Right.Hit) {
        FootRun.Weight = 0.0f;
        FootRun.PelvisHeightOffsetM = 0.0f;
        return;
    }
    const f32 ScaleY = std::max(0.01f, std::abs(Pose.Transform.Scale.y));
    const f32 LeftDeltaY = Left.Hit ? Left.DeltaY : 0.0f;
    const f32 RightDeltaY = Right.Hit ? Right.DeltaY : 0.0f;
    const f32 LowestFootDelta = std::min({0.0f, LeftDeltaY, RightDeltaY});
    const f32 TargetPelvisOffset = std::clamp(LowestFootDelta / ScaleY, -Foot.MaxPelvisDropM, 0.0f);
    const f32 InterpAlpha = 1.0f - std::exp(-Foot.PelvisInterpPerSec * StepDeltaSec);
    FootRun.PelvisHeightOffsetM = glm::mix(FootRun.PelvisHeightOffsetM, TargetPelvisOffset, InterpAlpha);
    FootRun.LeftFootTargetModelM = core::Vec3{Feet.LeftXz.x, (LeftDeltaY / ScaleY) + Foot.SoleHeightM, Feet.LeftXz.z};
    FootRun.RightFootTargetModelM =
        core::Vec3{Feet.RightXz.x, (RightDeltaY / ScaleY) + Foot.SoleHeightM, Feet.RightXz.z};
    FootRun.LeftFootModelNormal = Left.ModelNormal;
    FootRun.RightFootModelNormal = Right.ModelNormal;
    FootRun.Active = true;
    FootRun.Weight = glm::mix(FootRun.Weight, 1.0f, InterpAlpha);
}

}  // namespace plana::anim
