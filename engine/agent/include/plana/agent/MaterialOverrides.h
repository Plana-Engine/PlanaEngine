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

// Live material look overrides (agent material_inspect / material_patch / material_reset). Fields use the
// `<model>.cook.json` rule vocabulary (plana/asset/MaterialRule.h). Live only: an override lasts until it is reset
// or the engine quits; to keep it, add the reported cook_json_rule to the model's `.cook.json` and recook.
// Target is a material logical path (`<model>/mat_<n>`) or a cooked model name (every material its meshes use).
// The override map itself is the one the runtime hands to each frame's render scene (Runtime::GetMaterialOverrides).
// Each returns the tool's result JSON; NotFound for a material that does not exist, InvalidData for bad fields.
[[nodiscard]] core::Result<core::Json> InspectMaterials(runtime::Runtime& TargetRuntime, std::string_view Target);
[[nodiscard]] core::Result<core::Json> PatchMaterial(
    runtime::Runtime& TargetRuntime,
    std::string_view MaterialPath,
    const core::Json& Fields
);
// Drops the override of one material, or of every material when MaterialPath is empty; returns how many.
u32 ResetMaterialOverrides(runtime::Runtime& TargetRuntime, std::string_view MaterialPath);
// Every live override as {material path: values in the rule vocabulary}, and putting such a set back in place of
// all current overrides (undo of an AI chat turn). Restore fails on a material that no longer exists, after
// restoring the rest.
[[nodiscard]] core::Json CaptureMaterialOverrides(const runtime::Runtime& SourceRuntime);
[[nodiscard]] core::Result<void> RestoreMaterialOverrides(runtime::Runtime& TargetRuntime, const core::Json& Overrides);

}  // namespace plana::agent
