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

// What a straight-down ground ray found under a foot.
struct FootGroundHit {
    bool Hit = false;
    core::WorldPosition64 Position{};
    core::Vec3 Normal{0.0f, 1.0f, 0.0f};
};

// Casts one ray straight down from Origin for DistanceM. Animation has no scene queries, so the caller that can see
// physics (the humanoid bridge, gameplay.humanoid_post_physics) answers it.
using FootGroundProbe = std::function<FootGroundHit(const core::WorldPosition64& Origin, f64 DistanceM)>;

// The animated pose and body this tick that Foot Placement reads.
struct FootPlacementPose {
    const world::TransformComponent& Transform;
    const asset::HumanoidAvatarData* Avatar = nullptr;
    std::span<const core::Mat4> ModelMatrices;
    const LocomotionInputRuntimeComponent* Input = nullptr;
};

// One tick of Foot Placement: probes the ground under both feet (and ahead of the toes on flat ground) and moves the
// foot targets, foot normals, pelvis drop and weight in FootRun toward it, or blends them out when the character is
// off the ground, too fast, or the component is off.
void UpdateFootPlacement(
    const FootPlacementComponent& Foot,
    const FootPlacementPose& Pose,
    f32 StepDeltaSec,
    const FootGroundProbe& ProbeGround,
    FootPlacementRuntimeComponent& FootRun
);

}  // namespace plana::anim
