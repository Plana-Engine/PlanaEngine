#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "TestValueOf.h"
#include "plana/core/Json.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/CookSidecar.h"
#endif

#if defined(PLANA_HAS_COOKER)
namespace {

[[nodiscard]] std::string SidecarError(std::string_view Text) {
    const plana::core::Result<plana::cooker::CookSidecar> Parsed = plana::cooker::ParseCookSidecar(Text);
    if (Parsed) {
        return "<accepted>";
    }
    CHECK(Parsed.error().Code == plana::core::ErrorCode::InvalidData);
    return Parsed.error().Message;
}

}  // namespace

TEST_CASE("Cook sidecar reads the toon test kit rules and rejects malformed ones", "[cooker]") {
    using namespace plana;

    std::ifstream File(std::string(PLANA_TEST_CONTENT_DIR) + "/models/toon_test_kit/toon_test_kit.gltf.cook.json");
    REQUIRE(File.is_open());
    const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    const core::Result<cooker::CookSidecar> Parsed = cooker::ParseCookSidecar(Text);
    REQUIRE(Parsed);
    const cooker::CookSidecar& Sidecar = *Parsed;
    CHECK(Sidecar.OutlineNormals);
    REQUIRE(Sidecar.Materials.size() >= 3u);
    CHECK(Sidecar.Materials[0].Match == "*");
    CHECK_FALSE(Sidecar.Materials[0].Name.has_value());
    CHECK(Sidecar.Materials[0].LookFields == core::Json{{"ShadingModel", "Toon"}});
    CHECK(Sidecar.Materials[1].Match == "Kit_Face_SKIN");
    CHECK(Sidecar.Materials[1].TextureFiles.at(asset::MaterialTextureSlot::FaceSdf) == "face_sdf.png");
    CHECK(Sidecar.Materials[1].TextureFiles.size() == 1u);
    CHECK(Sidecar.Materials[1].LookFields == core::Json{{"FaceFeatureMap", true}, {"Role", "Face"}});
    REQUIRE(Sidecar.Materials.size() >= 7u);
    CHECK(Sidecar.Materials[6].Match == "Kit_Tops_CLOTH");
    CHECK(Sidecar.Materials[6].TextureFiles.at(asset::MaterialTextureSlot::ToonControl) == "toon_control_cloth.png");
    CHECK(Sidecar.Materials[6].LookFields["FabricSheen"] == true);

    SECTION("name rules, PMX summaries and absent keys") {
        const core::Result<cooker::CookSidecar> ParsedPmx = cooker::ParseCookSidecar(
            R"({"Materials": [{"Name": "Body", "Ramp": "r.png", "MatCap": "m.png", "Outline": false}],
                "Mmd": {"Bones": 3}})"
        );
        REQUIRE(ParsedPmx);
        const cooker::CookSidecar& Pmx = *ParsedPmx;
        CHECK_FALSE(Pmx.OutlineNormals);
        REQUIRE(Pmx.Materials.size() == 1u);
        CHECK(plana::test::ValueOf(Pmx.Materials[0].Name) == "Body");
        CHECK(Pmx.Materials[0].Match == "*");
        CHECK(Pmx.Materials[0].TextureFiles.at(asset::MaterialTextureSlot::Ramp) == "r.png");
        CHECK(Pmx.Materials[0].TextureFiles.at(asset::MaterialTextureSlot::MatCap) == "m.png");
        CHECK(Pmx.Materials[0].LookFields == core::Json{{"Outline", false}});

        const core::Result<cooker::CookSidecar> ParsedDetail = cooker::ParseCookSidecar(
            R"({"Materials": [{"Match": "Tile", "DetailNormal": "tile_detail.png", "DetailUvScale": 4}]})"
        );
        REQUIRE(ParsedDetail);
        const cooker::CookSidecar& Detail = *ParsedDetail;
        REQUIRE(Detail.Materials.size() == 1u);
        CHECK(Detail.Materials[0].TextureFiles.at(asset::MaterialTextureSlot::DetailNormal) == "tile_detail.png");
        CHECK(Detail.Materials[0].LookFields == core::Json{{"DetailUvScale", 4}});

        const core::Result<cooker::CookSidecar> Empty = cooker::ParseCookSidecar("{}");
        REQUIRE(Empty);
        CHECK(Empty->Materials.empty());
    }

    SECTION("the heights of a face to draw the shade for") {
        const core::Result<cooker::CookSidecar> ParsedFace = cooker::ParseCookSidecar(
            R"({"Materials": [{"Match": "Face", "FaceShade": {"EyeHeightM": 1.4, "ChinHeightM": 1.3}}]})"
        );
        REQUIRE(ParsedFace);
        REQUIRE(ParsedFace->Materials[0].FaceShade);
        CHECK(plana::test::ValueOf(ParsedFace->Materials[0].FaceShade).EyeHeightM == 1.4f);
        CHECK(plana::test::ValueOf(ParsedFace->Materials[0].FaceShade).ChinHeightM == 1.3f);
        CHECK(SidecarError(R"({"Materials": [{"FaceSdf": "a.png", "FaceShade": {}}]})").contains("FaceShade"));
        CHECK(
            SidecarError(R"({"Materials": [{"ToonControl": "a.png", "HairShadeLocks": 9}]})").contains("HairShadeLocks")
        );
    }

    SECTION("humanoid bones name the model's own joints") {
        const core::Result<cooker::CookSidecar> Bones =
            cooker::ParseCookSidecar(R"({"HumanoidBones": {"leftHand": "Paw_L", "jaw": ""}})");
        REQUIRE(Bones);
        REQUIRE(Bones->HumanoidBones.size() == 2u);
        CHECK(SidecarError(R"({"HumanoidBones": {"tail": "Tail"}})").find("HumanoidBones.tail") != std::string::npos);
        CHECK(
            SidecarError(R"({"HumanoidBones": {"leftHand": "Paw", "rightHand": "Paw"}})").find("another bone") !=
            std::string::npos
        );
        CHECK(SidecarError(R"({"HumanoidBones": {"leftHand": 3}})").find("leftHand") != std::string::npos);
    }

    SECTION("malformed sidecars name the bad key") {
        CHECK(SidecarError("{").find("not valid JSON") != std::string::npos);
        CHECK(SidecarError("[]").find("must be an object") != std::string::npos);
        CHECK(SidecarError(R"({"OutlineNormals": 1})").find("OutlineNormals") != std::string::npos);
        CHECK(SidecarError(R"({"Materials": {}})").find("Materials") != std::string::npos);
        CHECK(SidecarError(R"({"Materials": [3]})").find("Materials[0]") != std::string::npos);
        CHECK(SidecarError(R"({"Materials": [{"Name": 3}]})").find("Name") != std::string::npos);
        CHECK(
            SidecarError(R"({"Materials": [{"Name": "A", "Match": "B"}]})").find("together with name") !=
            std::string::npos
        );
        CHECK(SidecarError(R"({"Materials": [{"Ramp": ["a.png"]}]})").find("Ramp") != std::string::npos);
        CHECK(SidecarError(R"({"Materials": [{"Colour": "red"}]})").find("Colour") != std::string::npos);
        CHECK(SidecarError(R"({"Materials": [{}, {"Role": "Tail"}]})").find("Materials[1].Role") != std::string::npos);
        CHECK(
            SidecarError(R"({"Materials": [{"CustomParams": [1, 2, 3, 4, 5]}]})").find("CustomParams") !=
            std::string::npos
        );
        CHECK(SidecarError(R"({"Textures": []})").find("Textures") != std::string::npos);
    }
}
#endif
