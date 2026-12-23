#pragma once

#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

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
u32 ResetMaterialOverrides(runtime::Runtime& TargetRuntime, std::string_view MaterialPath);
[[nodiscard]] core::Json CaptureMaterialOverrides(const runtime::Runtime& SourceRuntime);
[[nodiscard]] core::Json DescribeMaterialLook(runtime::Runtime& TargetRuntime, std::string_view MaterialPath);
[[nodiscard]] core::Result<void> RestoreMaterialLook(
    runtime::Runtime& TargetRuntime,
    std::string_view MaterialPath,
    const core::Json& FieldsBefore
);

}  // namespace plana::agent
