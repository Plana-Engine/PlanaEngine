#pragma once

#include <functional>
#include <span>

#include "plana/anim/AnimationComponents.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::asset {
struct HumanoidAvatarData;
}  // namespace plana::asset

namespace plana::world {
struct TransformComponent;
}  // namespace plana::world

namespace plana::anim {

struct FootGroundHit {
    bool Hit = false;
    core::WorldPosition64 Position{};
    core::Vec3 Normal = core::Axis::Up;
};

using FootGroundProbe = std::function<FootGroundHit(const core::WorldPosition64& Origin, f64 DistanceM)>;

struct FootPlacementParams {
    f32 RayUpMarginM = 0.52f;
    f32 RayDownMarginM = 0.65f;
    f32 MaxPelvisDropM = 0.4f;
    f32 PelvisInterpPerSec = 22.0f;
    f32 MaxSpeedMps = 7.5f;
    f32 BlendOutPerSec = 10.0f;
};

struct FootPlacementPose {
    const world::TransformComponent& Transform;
    const asset::HumanoidAvatarData* Avatar = nullptr;
    std::span<const core::Mat4> ModelMatrices;
    const LocomotionInputRuntimeComponent* Input = nullptr;
    bool OnlySeenSmall = false;
};

void UpdateFootPlacement(
    const FootPlacementParams& Foot,
    const FootPlacementPose& Pose,
    f32 StepDeltaSec,
    const FootGroundProbe& ProbeGround,
    FootPlacementRuntimeComponent& FootRun
);

}  // namespace plana::anim
