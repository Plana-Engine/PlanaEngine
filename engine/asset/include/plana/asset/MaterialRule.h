#pragma once

#include <span>
#include <string>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"

// Per-material look fields shared by the `<model>.cook.json` "materials" rules and `.material.json` files
// (tools/cooker) and the live `material_patch` command, so all speak one vocabulary and a live tweak can be saved into
// either as is:
//   base_color     3 or 4 numbers (rgb, a), emissive 3 numbers
//   metallic, roughness, normal_scale, occlusion_strength, alpha_cutoff   numbers
//   alpha_mode     "Opaque" | "Mask" | "Blend", double_sided bool
//   shading_model  "LitPbr" | "Unlit" | "Toon"
//   role           "None" | "Face" | "Skin" | "Hair" | "Eye" | "Brow" | "Cloth" | "Metal"
//   outline, see_through, eye_parallax, fabric_sheen, face_feature_map   bool
//   custom_params  up to 4 numbers: ShadingShift, ShadingToony, ShadeColor luminance, (reserved)
//   toon_params    up to 4 numbers: OutlineWidthScale, RimScale, SpecularScale, ShadowScale
//   shade_color    up to 3 numbers (also turns the MToon shade color on)
//   outline_color  up to 4 numbers: rgb tint, a = blend toward it
//   ior            number: 0 (infinite) or at least 1 (glTF KHR_materials_ior)
//   specular_factor number, specular_color up to 3 numbers (glTF KHR_materials_specular)
//   clearcoat      up to 2 numbers: factor, roughness (glTF KHR_materials_clearcoat)
//   detail_uv_scale, detail_normal_scale   numbers for the detail normal map (UV tiling > 0, strength)
// Number arrays may be shorter than the field; missing entries keep their value. Texture keys (face_sdf, ramp,
// matcap, detail_normal, toon_control) need cooking and are handled only by the cooker.
namespace plana::asset {

// The look fields as one reflected value, so the Editor shows them as rows and a row's edit is a rule field: each
// field's JSON key is its rule key.
struct MaterialLook {
    ShadingModelId ShadingModel = ShadingModelId::LitPbr;
    MaterialPartRole Role = MaterialPartRole::None;
    core::Vec4 BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec3 Emissive{0.0f, 0.0f, 0.0f};
    f32 Metallic = 0.0f;
    f32 Roughness = 1.0f;
    f32 NormalScale = 1.0f;
    f32 OcclusionStrength = 1.0f;
    MaterialAlphaMode AlphaMode = MaterialAlphaMode::Opaque;
    f32 AlphaCutoff = 0.5f;
    bool DoubleSided = false;
    bool Outline = true;
    bool SeeThrough = true;
    bool EyeParallax = false;
    bool FabricSheen = false;
    bool FaceFeatureMap = false;
    core::Vec4 CustomParams{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 ToonParams{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec3 ShadeColor{1.0f, 1.0f, 1.0f};
    core::Vec4 OutlineColor{0.0f, 0.0f, 0.0f, 0.0f};
    f32 Ior = 1.5f;
    f32 SpecularFactor = 1.0f;
    core::Vec3 SpecularColor{1.0f, 1.0f, 1.0f};
    core::Vec2 Clearcoat{0.0f, 0.0f};
    f32 DetailUvScale = 8.0f;
    f32 DetailNormalScale = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] MaterialLook ReadMaterialLook(const MaterialBinaryDescription& Description);

[[nodiscard]] std::span<const std::string_view> MaterialRuleFieldKeys();
[[nodiscard]] bool IsMaterialRuleField(std::string_view Key);

[[nodiscard]] core::Result<MaterialBinaryDescription> ApplyMaterialRuleFields(
    const core::Json& Rule,
    const MaterialBinaryDescription& Description,
    std::string_view ErrorPath = "material rule"
);

[[nodiscard]] core::Json DescribeMaterialRuleFields(const MaterialBinaryDescription& Description);

[[nodiscard]] bool ParseMaterialPartRole(std::string_view Name, MaterialPartRole& OutRole) noexcept;
[[nodiscard]] const char* MaterialPartRoleName(MaterialPartRole Role) noexcept;

}  // namespace plana::asset
