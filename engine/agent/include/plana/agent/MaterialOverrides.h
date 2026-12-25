#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

[[nodiscard]] core::Result<core::Json> InspectMaterials(runtime::Runtime& TargetRuntime, std::string_view Target);
[[nodiscard]] core::Result<core::Json> PatchMaterial(
    runtime::Runtime& TargetRuntime,
    std::string_view MaterialPath,
    const core::Json& Fields
);
[[nodiscard]] core::Result<core::Json> SaveMaterial(runtime::Runtime& TargetRuntime, std::string_view MaterialPath);

}  // namespace plana::agent
