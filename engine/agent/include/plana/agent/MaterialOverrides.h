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
// Writes a material's live look into the file it is cooked from: the model's <model>.cook.json (one rule matching the
// glTF material's name, placed last so it wins) or the material instance's .material.json. The live look stays as it
// is; the next build cooks the file.
[[nodiscard]] core::Result<core::Json> SaveMaterial(runtime::Runtime& TargetRuntime, std::string_view MaterialPath);
u32 ResetMaterialOverrides(runtime::Runtime& TargetRuntime, std::string_view MaterialPath);
[[nodiscard]] core::Json CaptureMaterialOverrides(const runtime::Runtime& SourceRuntime);
[[nodiscard]] core::Result<void> RestoreMaterialOverrides(runtime::Runtime& TargetRuntime, const core::Json& Overrides);

}  // namespace plana::agent
