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

struct FootPlacementPose {
    const world::TransformComponent& Transform;
    const asset::HumanoidAvatarData* Avatar = nullptr;
    std::span<const core::Mat4> ModelMatrices;
    const LocomotionInputRuntimeComponent* Input = nullptr;
};

void UpdateFootPlacement(
    const FootPlacementComponent& Foot,
    const FootPlacementPose& Pose,
    f32 StepDeltaSec,
    const FootGroundProbe& ProbeGround,
    FootPlacementRuntimeComponent& FootRun
);

}  // namespace plana::anim
