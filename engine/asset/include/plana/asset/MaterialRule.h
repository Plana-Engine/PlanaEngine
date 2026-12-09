#pragma once

#include <span>
#include <string>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Json.h"

// Per-material look fields shared by the `<model>.cook.json` "materials" rules (tools/cooker) and the live
// `material_patch` agent tool, so both speak one vocabulary and a live tweak can be pasted into the sidecar as is:
//   shading_model  "LitPbr" | "Unlit" | "Toon"
//   role           "None" | "Face" | "Skin" | "Hair" | "Eye" | "Brow" | "Cloth" | "Metal"
//   outline, see_through, eye_parallax   bool
//   custom_params  up to 4 numbers: ShadingShift, ShadingToony, ShadeColor luminance, (reserved)
//   toon_params    up to 4 numbers: OutlineWidthScale, RimScale, SpecularScale, ShadowScale
//   shade_color    up to 3 numbers (also turns the MToon shade color on)
//   outline_color  up to 4 numbers: rgb tint, a = blend toward it
//   ior            number: 0 (infinite) or at least 1 (glTF KHR_materials_ior)
//   specular_factor number, specular_color up to 3 numbers (glTF KHR_materials_specular)
//   clearcoat      up to 2 numbers: factor, roughness (glTF KHR_materials_clearcoat)
//   detail_uv_scale, detail_normal_scale   numbers for the detail normal map (UV tiling > 0, strength)
// Number arrays may be shorter than the field; missing entries keep their value. Texture keys (face_sdf, ramp,
// matcap, detail_normal) need cooking and are handled only by the cooker.
namespace plana::asset {

// Keys ApplyMaterialRuleFields understands.
[[nodiscard]] std::span<const std::string_view> MaterialRuleFieldKeys() noexcept;
[[nodiscard]] bool IsMaterialRuleField(std::string_view Key) noexcept;

// Applies every look field present in Rule to Description and ignores other keys (the cooker's match / texture keys).
// Returns false with OutError on the first malformed value, leaving Description unchanged. ErrorPath names the rule in
// OutError ("cook sidecar.materials[2]").
[[nodiscard]] bool ApplyMaterialRuleFields(
    const core::Json& Rule,
    MaterialBinaryDescription& Description,
    std::string& OutError,
    std::string_view ErrorPath = "material rule"
);

// Description's look fields in the same vocabulary (every key above).
[[nodiscard]] core::Json DescribeMaterialRuleFields(const MaterialBinaryDescription& Description);

[[nodiscard]] bool ParseMaterialPartRole(std::string_view Name, MaterialPartRole& OutRole) noexcept;
[[nodiscard]] const char* MaterialPartRoleName(MaterialPartRole Role) noexcept;

}  // namespace plana::asset
