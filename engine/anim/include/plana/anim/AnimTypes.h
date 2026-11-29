#pragma once

#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::anim {

struct JointLocalTransform {
    core::Vec3 Translation{0.0f, 0.0f, 0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] core::Mat4 ToMatrix() const noexcept {
        return glm::translate(core::Mat4{1.0f}, Translation) * glm::mat4_cast(Rotation) *
               glm::scale(core::Mat4{1.0f}, Scale);
    }
};

struct TwoBoneIkTarget {
    bool Enabled = false;
    i32 RootJointIndex = -1;
    i32 MidJointIndex = -1;
    i32 EndJointIndex = -1;
    core::Vec3 TargetModelPos{0.0f, 0.0f, 0.0f};
    core::Vec3 PoleVectorModelDir{0.0f, 0.0f, 1.0f};
    f32 Weight = 1.0f;
};

struct EvaluatedSkeletonPose {
    std::vector<JointLocalTransform> LocalPoses;
    std::vector<core::Mat4> ModelSpaceMatrices;
    std::vector<core::Mat4> SkinningMatrices;
};

}  // namespace plana::anim
