#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <string>
#include <vector>

#include "plana/core/Json.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#endif

// VRM 1.0 / VRM 0.x metadata the glTF cooker reads from the raw glTF JSON: morph names and weights, MToon hints,
// humanoid bone nodes and expressions.

#if defined(PLANA_HAS_COOKER)
namespace {

using Catch::Approx;
using namespace plana;

}  // namespace

TEST_CASE("VRM 1.0 metadata: morph names, MToon hints, humanoid bones and expressions", "[cooker][vrm]") {
    const core::Json Gltf = plana::test::ParseJsonText(R"({
        "asset": {"version": "2.0"},
        "meshes": [
            {"primitives": [{"targets": [{}, {}, {}], "extras": {"targetNames": ["Blink", "Joy"]}}],
             "weights": [0.25, 0.5]},
            {"primitives": [{"attributes": {}}]}
        ],
        "materials": [
            {"name": "Skin", "extensions": {"VRMC_materials_mtoon": {
                "shadingShiftFactor": -0.1, "shadeColorFactor": [0.5, 0.25, 1.0],
                "shadeMultiplyTexture": {"index": 3}}}},
            {"name": "Plain"}
        ],
        "extensions": {"VRMC_vrm": {
            "specVersion": "1.0",
            "humanoid": {"humanBones": {"hips": {"node": 4}, "notABone": {"node": 9}}},
            "expressions": {
                "preset": {
                    "happy": {"isBinary": true, "morphTargetBinds": [
                        {"node": 1, "index": 1, "weight": 0.8}, {"node": -1, "index": 0}]},
                    "neutral": {},
                    "sad": {"morphTargetBinds": []}
                },
                "custom": {"Wink": {"morphTargetBinds": [{"node": 1, "index": 0}]}}
            }
        }}
    })");

    const core::Result<cooker::VrmExtractedMetadata> Extracted = cooker::ExtractVrmAndMorphMetadata(Gltf);
    REQUIRE(Extracted);
    const cooker::VrmExtractedMetadata& Meta = *Extracted;
    CHECK(Meta.IsVrm1);
    CHECK_FALSE(Meta.IsVrm0);

    REQUIRE(Meta.MeshMorphTargetNames.size() == 2u);
    CHECK(Meta.MeshMorphTargetNames[0] == std::vector<std::string>{"Blink", "Joy", "morph_2"});
    CHECK(Meta.MeshMorphTargetNames[1].empty());
    CHECK(Meta.MeshDefaultMorphWeights[0] == std::vector<f32>{0.25f, 0.5f, 0.0f});
    CHECK(Meta.MeshDefaultMorphWeights[1].empty());

    REQUIRE(Meta.MaterialHints.size() == 2u);
    const cooker::VrmMaterialHint& Skin = Meta.MaterialHints[0];
    CHECK(Skin.IsMToon);
    CHECK(Skin.CustomParams[0] == Approx(-0.1f));
    CHECK(Skin.CustomParams[1] == Approx(0.9f));
    CHECK(Skin.HasShadeColor);
    CHECK(Skin.ShadeColor[2] == Approx(1.0f));
    CHECK(Skin.CustomParams[2] == Approx(0.2126f * 0.5f + 0.7152f * 0.25f + 0.0722f));
    CHECK(Skin.ShadeMultiplyTextureIndex == 3);
    CHECK_FALSE(Meta.MaterialHints[1].IsMToon);

    CHECK(Meta.ExplicitBoneNodeIndices[static_cast<usize>(asset::HumanoidBoneId::Hips)] == 4);

    // happy (one valid bind), neutral (kept without binds), Wink (custom); sad has no binds and is dropped.
    REQUIRE(Meta.Expressions.size() == 3u);
    const cooker::VrmRawExpressionHint* Happy = nullptr;
    const cooker::VrmRawExpressionHint* Wink = nullptr;
    for (const cooker::VrmRawExpressionHint& Hint : Meta.Expressions) {
        if (Hint.CustomName == "happy") {
            Happy = &Hint;
        } else if (Hint.CustomName == "Wink") {
            Wink = &Hint;
        }
    }
    REQUIRE(Happy != nullptr);
    CHECK(Happy->Preset == asset::ExpressionPresetId::Happy);
    CHECK(Happy->IsBinary);
    REQUIRE(Happy->MorphBinds.size() == 1u);
    CHECK(Happy->MorphBinds[0].NodeIndex == 1);
    CHECK(Happy->MorphBinds[0].WeightScale == Approx(0.8f));
    REQUIRE(Wink != nullptr);
    CHECK(Wink->Preset == asset::ExpressionPresetId::Invalid);
    CHECK(Wink->MorphBinds[0].WeightScale == Approx(1.0f));
}

TEST_CASE("VRM 0.x metadata: humanoid bones, blend shape groups and MToon material properties", "[cooker][vrm]") {
    const core::Json Gltf = plana::test::ParseJsonText(R"({
        "materials": [{"name": "Hair"}, {"name": "Cloth"}, {"name": "Face"}],
        "extensions": {"VRM": {
            "humanoid": {"humanBones": [{"bone": "hips", "node": 2}, {"bone": "unknownBone", "node": 5}]},
            "blendShapeMaster": {"blendShapeGroups": [
                {"name": "Joy", "presetName": "joy", "binds": [{"mesh": 0, "index": 2, "weight": 50}]},
                {"name": "Fun", "presetName": "unknown", "isBinary": true, "binds": [{"mesh": 1, "index": 0}]},
                {"name": "Empty", "presetName": "sorrow", "binds": []}
            ]},
            "materialProperties": [
                {"shader": "VRM/MToon", "floatProperties": {"_ShadeShift": 0.2, "_BlendMode": 1, "_Cutoff": 0.3,
                 "_CullMode": 0}, "vectorProperties": {"_ShadeColor": [0.5, 0.5, 0.5, 1.0]},
                 "textureProperties": {"_ShadeTexture": 7}},
                {"shader": "VRM/MToon", "floatProperties": {"_BlendMode": 2, "_CullMode": 2}},
                {"shader": "Standard"},
                {"shader": "VRM/MToon"}
            ]
        }}
    })");

    const core::Result<cooker::VrmExtractedMetadata> Extracted = cooker::ExtractVrmAndMorphMetadata(Gltf);
    REQUIRE(Extracted);
    const cooker::VrmExtractedMetadata& Meta = *Extracted;
    CHECK(Meta.IsVrm0);
    CHECK(Meta.ExplicitBoneNodeIndices[static_cast<usize>(asset::HumanoidBoneId::Hips)] == 2);

    REQUIRE(Meta.Expressions.size() == 2u);
    CHECK(Meta.Expressions[0].CustomName == "Joy");
    CHECK(Meta.Expressions[0].MorphBinds[0].WeightScale == Approx(0.5f));
    CHECK(Meta.Expressions[1].CustomName == "Fun");
    CHECK(Meta.Expressions[1].IsBinary);
    CHECK(Meta.Expressions[1].MorphBinds[0].WeightScale == Approx(1.0f));

    REQUIRE(Meta.MaterialHints.size() == 3u);
    const cooker::VrmMaterialHint& Hair = Meta.MaterialHints[0];
    CHECK(Hair.IsMToon);
    CHECK(Hair.CustomParams[0] == Approx(0.2f));
    CHECK(Hair.CustomParams[1] == Approx(0.9f));
    CHECK(Hair.OverrideAlphaMode);
    CHECK(Hair.AlphaMode == asset::MaterialAlphaMode::Mask);
    CHECK(Hair.AlphaCutoff == Approx(0.3f));
    CHECK(Hair.OverrideDoubleSided);
    CHECK(Hair.DoubleSided);
    CHECK(Hair.HasShadeColor);
    CHECK(Hair.ShadeColor[0] == Approx(std::pow(0.5f, 2.2f)));
    CHECK(Hair.ShadeMultiplyTextureIndex == 7);
    const cooker::VrmMaterialHint& Cloth = Meta.MaterialHints[1];
    CHECK(Cloth.AlphaMode == asset::MaterialAlphaMode::Blend);
    CHECK_FALSE(Cloth.DoubleSided);
    CHECK_FALSE(Meta.MaterialHints[2].IsMToon);
}

TEST_CASE("VRM metadata with a wrong type fails with the JSON path", "[cooker][vrm]") {
    const core::Result<cooker::VrmExtractedMetadata> Failed = cooker::ExtractVrmAndMorphMetadata(
        plana::test::ParseJsonText(
            R"({"extensions": {"VRM": {"humanoid": {"humanBones": [{"bone": "hips", "node": "2"}]}}}})"
        )
    );
    REQUIRE_FALSE(Failed);
    CHECK(Failed.error().Code == core::ErrorCode::InvalidData);
    CHECK(Failed.error().Message.find("extensions.VRM.humanoid.humanBones[0].node") != std::string::npos);

    const core::Result<cooker::VrmExtractedMetadata> Plain =
        cooker::ExtractVrmAndMorphMetadata(plana::test::ParseJsonText(R"({"nodes": []})"));
    REQUIRE(Plain);
    CHECK_FALSE(Plain->IsVrm0);
    CHECK_FALSE(Plain->IsVrm1);
    CHECK(Plain->Expressions.empty());
}
#endif
