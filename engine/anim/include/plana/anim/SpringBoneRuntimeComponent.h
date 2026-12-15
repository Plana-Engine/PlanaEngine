#pragma once

#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/Reflection.h"

namespace plana::anim {

struct AnimationWriteKey;
struct SpringBoneComponent;

struct SpringBoneRuntimeComponent {
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SpringBoneComponent;

    SpringBoneSimState Simulation;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
