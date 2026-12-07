#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/asset/AssetFormat.h"

// Per-material look fields shared by the `<model>.cook.json` "materials" rules (tools/cooker) and the live
// `material.patch` agent tool, so both speak one vocabulary and a live tweak can be pasted into the sidecar as is:
//   shading_model  "LitPbr" | "Unlit" | "Toon"
//   role           "None" | "Face" | "Skin" | "Hair" | "Eye" | "Brow" | "Cloth" | "Metal"
//   outline, see_through, eye_parallax   bool
//   custom_params  up to 4 numbers: ShadingShift, ShadingToony, ShadeColor luminance, (reserved)
//   toon_params    up to 4 numbers: OutlineWidthScale, RimScale, SpecularScale, ShadowScale
//   shade_color    up to 3 numbers (also turns the MToon shade color on)
//   outline_color  up to 4 numbers: rgb tint, a = blend toward it
// Number arrays may be shorter than the field; missing entries keep their value. Texture keys (face_sdf, ramp,
// matcap) need cooking and are handled only by the cooker.
namespace plana::asset {

// Keys ApplyMaterialRuleFields understands.
[[nodiscard]] bool IsMaterialRuleField(std::string_view Key) noexcept;

// Applies every look field present in Rule to Description and ignores other keys (the cooker's match / texture keys).
// Returns false with OutError on the first malformed value, leaving Description unchanged. ErrorPath names the rule in
// OutError ("cook sidecar.materials[2]").
[[nodiscard]] bool ApplyMaterialRuleFields(
    const nlohmann::json& Rule,
    MaterialBinaryDescription& Description,
    std::string& OutError,
    std::string_view ErrorPath = "material rule"
);

// Description's look fields in the same vocabulary (every key above).
[[nodiscard]] nlohmann::json DescribeMaterialRuleFields(const MaterialBinaryDescription& Description);

[[nodiscard]] bool ParseMaterialPartRole(std::string_view Name, MaterialPartRole& OutRole) noexcept;
[[nodiscard]] const char* MaterialPartRoleName(MaterialPartRole Role) noexcept;

}  // namespace plana::asset
