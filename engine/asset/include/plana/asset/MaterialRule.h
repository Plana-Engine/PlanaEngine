#pragma once

#include <span>
#include <string>
#include <string_view>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"

namespace plana::asset {

struct MaterialLook {
    ShadingModelId ShadingModel = ShadingModelId::LitPbr;
    MaterialPartRole Role = MaterialPartRole::None;
    core::Vec4 BaseColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec3 EmissiveNits{0.0f, 0.0f, 0.0f};
    f32 Metallic = 0.0f;
    f32 Roughness = 1.0f;
    f32 NormalScale = 1.0f;
    f32 OcclusionStrength = 1.0f;
    MaterialAlphaMode AlphaMode = MaterialAlphaMode::Opaque;
    f32 AlphaCutoff = 0.5f;
    bool DoubleSided = false;
    bool Outline = true;
    f32 OutlineWidthScale = 1.0f;
    bool SeeThrough = true;
    bool EyeParallax = false;
    bool FabricSheen = false;
    bool FaceFeatureMap = false;
    bool PaintedEyeHighlights = false;
    core::Vec4 CustomParams{0.0f, 0.0f, 0.0f, 0.0f};
    f32 ShadingShift = 0.0f;
    core::Vec3 ShadeColor{1.0f, 1.0f, 1.0f};
    core::Vec4 OutlineColor{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 SkinUnderFabric{0.0f, 0.0f, 0.0f, 0.0f};
    f32 RimScale = 1.0f;
    f32 SpecularScale = 1.0f;
    f32 ShadowScale = 1.0f;
    f32 Ior = 1.5f;
    f32 SpecularFactor = 1.0f;
    core::Vec3 SpecularColor{1.0f, 1.0f, 1.0f};
    core::Vec2 Clearcoat{0.0f, 0.0f};
    f32 DetailUvScale = 8.0f;
    f32 DetailNormalScale = 1.0f;
    f32 ReliefDepthM = 0.0f;
    f32 WindBend = 0.0f;
    f32 WindFlutterM = 0.0f;
    f32 Translucency = 0.0f;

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

}  // namespace plana::asset
