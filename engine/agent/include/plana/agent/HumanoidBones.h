#pragma once

#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

// Which bone of a cooked model is which humanoid bone.
[[nodiscard]] core::Result<core::Json> InspectHumanoidBones(
    runtime::Runtime& TargetRuntime,
    std::string_view Model,
    bool IncludeJoints
);

// Merges Bones into the "humanoid_bones" of the model's .cook.json. A null removes the entry, so that the cooker finds
// that bone by its name again.
[[nodiscard]] core::Result<core::Json> SaveHumanoidBones(
    runtime::Runtime& TargetRuntime,
    std::string_view Model,
    const core::Json& Bones
);

}  // namespace plana::agent
