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
// Why material_save cannot write this material into a file, or nothing when it can.
[[nodiscard]] core::Result<void> CheckMaterialCanBeSaved(
    runtime::Runtime& TargetRuntime,
    std::string_view MaterialPath,
    std::string_view SourceName
);
[[nodiscard]] core::Result<core::Json> SaveMaterial(runtime::Runtime& TargetRuntime, std::string_view MaterialPath);

}  // namespace plana::agent
