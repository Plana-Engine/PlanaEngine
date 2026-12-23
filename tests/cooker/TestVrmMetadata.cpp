#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#endif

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
    // VRM 0.x shades from 0.2 and is fully lit from 0.28; as VRM 1.0 that is a shift of -0.24.
    CHECK(Hair.CustomParams[0] == Approx(-0.24f));
    CHECK(Hair.CustomParams[1] == Approx(0.96f));
    CHECK(Hair.OverrideAlphaMode);
    CHECK(Hair.AlphaMode == asset::MaterialAlphaMode::Mask);
    CHECK(Hair.AlphaCutoff == Approx(0.3f));
    CHECK(Hair.OverrideDoubleSided);
    CHECK(Hair.DoubleSided);
    CHECK(Hair.HasShadeColor);
    CHECK(Hair.ShadeColor[0] == Approx(std::pow(0.5f, 2.2f)));
    CHECK(Hair.ShadeMultiplyTextureIndex == 7);
    const cooker::VrmMaterialHint& Cloth = Meta.MaterialHints[1];
    CHECK(Cloth.CustomParams[0] == Approx(-0.05f));
    CHECK(Cloth.CustomParams[1] == Approx(0.95f));
    CHECK(Cloth.AlphaMode == asset::MaterialAlphaMode::Blend);
    CHECK_FALSE(Cloth.DoubleSided);
    CHECK_FALSE(Meta.MaterialHints[2].IsMToon);
}

TEST_CASE("A VRM 0.x material that is always lit stays always lit", "[cooker][vrm]") {
    const core::Result<cooker::VrmExtractedMetadata> Extracted =
        cooker::ExtractVrmAndMorphMetadata(plana::test::ParseJsonText(R"({
        "materials": [{"name": "Face"}],
        "extensions": {"VRM": {"materialProperties": [
            {"shader": "VRM/MToon", "floatProperties": {"_ShadeShift": -1.0, "_ShadeToony": 1.0}}
        ]}}
    })"));
    REQUIRE(Extracted);
    REQUIRE(Extracted->MaterialHints.size() == 1u);
    CHECK(Extracted->MaterialHints[0].CustomParams[0] == Approx(1.0f));
    CHECK(Extracted->MaterialHints[0].CustomParams[1] == Approx(1.0f));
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
TEST_CASE("Raw glTF JSON comes from .gltf text or the GLB JSON chunk, or the reason it cannot", "[cooker][vrm]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_raw_gltf_json_test");
    const auto WriteFile = [&Temporary](const std::string& Name, std::string_view Bytes) {
        const std::filesystem::path FilePath = Temporary.Path / Name;
        std::ofstream(FilePath, std::ios::binary).write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
        return FilePath;
    };
    const auto Glb = [](u32 JsonBytes, std::string_view Json) {
        const std::array<u32, 5> Header = {0x46546C67u, 2u, 0u, JsonBytes, 0x4E4F534Au};
        std::string Bytes(sizeof(Header), '\0');
        std::memcpy(Bytes.data(), Header.data(), sizeof(Header));
        return Bytes + std::string(Json);
    };

    const core::Result<core::Json> Text = cooker::ExtractRawGltfJsonFromFile(WriteFile("a.gltf", R"({"asset": {}})"));
    REQUIRE(Text.has_value());
    CHECK(Text->Contains("asset"));
    const core::Result<core::Json> Binary =
        cooker::ExtractRawGltfJsonFromFile(WriteFile("b.glb", Glb(13u, R"({"asset": {}})")));
    REQUIRE(Binary.has_value());
    CHECK(Binary->Contains("asset"));

    CHECK(
        test::FailureMessage(cooker::ExtractRawGltfJsonFromFile(Temporary.Path / "none.gltf"))
            .ends_with("cannot be opened")
    );
    CHECK(test::FailureMessage(cooker::ExtractRawGltfJsonFromFile(WriteFile("empty.gltf", ""))).ends_with("is empty"));
    CHECK(
        test::FailureMessage(cooker::ExtractRawGltfJsonFromFile(WriteFile("list.gltf", "[1, 2]"))) ==
        "the glTF JSON is not an object"
    );
    CHECK(
        test::FailureMessage(cooker::ExtractRawGltfJsonFromFile(WriteFile("broken.gltf", "{\"asset\":")))
            .starts_with("the glTF JSON does not parse: ")
    );
    CHECK(
        test::FailureMessage(cooker::ExtractRawGltfJsonFromFile(WriteFile("cut.glb", Glb(400u, "{}")))) ==
        "the GLB JSON chunk runs past the end of the file"
    );
}
#endif
