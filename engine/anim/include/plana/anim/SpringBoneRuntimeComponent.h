#pragma once

#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/Reflection.h"

namespace plana::anim {

// Defined in engine/anim/src only (AnimatorRuntimeComponent.h declares it too).
struct AnimationWriteKey;
// The game component this one follows (AnimationComponents.h).
struct SpringBoneComponent;

// SpringBone swing of one entity carried from tick to tick (Verlet tails, anchor and collider poses of the last
// tick). Runtime only: never saved to scenes, kept across scene hot reloads. anim.prepare adds it to every
// SpringBone entity (and removes it with the SpringBone); anim.spring_bone steps it.
struct SpringBoneRuntimeComponent {
    // Only anim changes this component (AGENTS.md rule `write-owner`).
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SpringBoneComponent;

    SpringBoneSimState Simulation;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
