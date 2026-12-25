#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::asset {
class AssetManager;
struct MaterialBinaryDescription;
}  // namespace plana::asset

namespace plana::runtime {

class Runtime;

[[nodiscard]] bool LoadCookedMaterial(
    asset::AssetManager& Assets,
    std::string_view MaterialPath,
    asset::MaterialBinaryDescription& OutDescription,
    std::string& OutSourceName
);

u32 ResetMaterialOverrides(Runtime& TargetRuntime, std::string_view MaterialPath);
// Material path -> its fields as edited, and back; gives what could not be edited again.
[[nodiscard]] core::Json CaptureMaterialOverrides(const Runtime& SourceRuntime);
[[nodiscard]] std::vector<std::string> RestoreMaterialOverrides(Runtime& TargetRuntime, const core::Json& Overrides);

// The same without those that are saved and only wait for a cook.
[[nodiscard]] core::Json CaptureUnsavedMaterials(const Runtime& SourceRuntime);

[[nodiscard]] core::Json DescribeMaterialLook(Runtime& TargetRuntime, std::string_view MaterialPath);
[[nodiscard]] core::Result<void> RestoreMaterialLook(
    Runtime& TargetRuntime,
    std::string_view MaterialPath,
    const core::Json& FieldsBefore
);

}  // namespace plana::runtime
