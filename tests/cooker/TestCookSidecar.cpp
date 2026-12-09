#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "plana/core/Json.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/CookSidecar.h"
#endif

// The `<model>.cook.json` sidecar the glTF cooker reads next to a model (scripts/build_toon_test_kit.py and
// scripts/convert_pmx_to_gltf.py write it).

#if defined(PLANA_HAS_COOKER)
namespace {

[[nodiscard]] std::string SidecarError(std::string_view Text) {
    plana::cooker::CookSidecar Sidecar;
    std::string Error;
    return plana::cooker::ParseCookSidecar(Text, Sidecar, Error) ? std::string{"<accepted>"} : Error;
}

}  // namespace

TEST_CASE("Cook sidecar reads the toon test kit rules and rejects malformed ones", "[cooker]") {
    using namespace plana;

    std::ifstream File(std::string(PLANA_TEST_CONTENT_DIR) + "/models/toon_test_kit/toon_test_kit.cook.json");
    REQUIRE(File.is_open());
    const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    cooker::CookSidecar Sidecar;
    std::string Error;
    REQUIRE(cooker::ParseCookSidecar(Text, Sidecar, Error));
    CHECK(Sidecar.OutlineNormals);
    REQUIRE(Sidecar.Materials.size() >= 3u);
    CHECK(Sidecar.Materials[0].Match == "*");
    CHECK_FALSE(Sidecar.Materials[0].Name.has_value());
    CHECK(Sidecar.Materials[0].LookFields == core::Json{{"shading_model", "Toon"}});
    CHECK(Sidecar.Materials[1].Match == "Kit_Face_SKIN");
    CHECK(Sidecar.Materials[1].FaceSdf == "face_sdf.png");
    CHECK(Sidecar.Materials[1].Ramp.empty());
    CHECK(Sidecar.Materials[1].LookFields == core::Json{{"role", "Face"}});

    SECTION("name rules, PMX summaries and absent keys") {
        cooker::CookSidecar Pmx;
        REQUIRE(
            cooker::ParseCookSidecar(
                R"({"materials": [{"name": "Body", "ramp": "r.png", "matcap": "m.png", "outline": false}],
                "mmd": {"bones": 3}})",
                Pmx,
                Error
            )
        );
        CHECK_FALSE(Pmx.OutlineNormals);
        REQUIRE(Pmx.Materials.size() == 1u);
        CHECK(Pmx.Materials[0].Name.value_or("") == "Body");
        CHECK(Pmx.Materials[0].Match == "*");
        CHECK(Pmx.Materials[0].Ramp == "r.png");
        CHECK(Pmx.Materials[0].MatCap == "m.png");
        CHECK(Pmx.Materials[0].LookFields == core::Json{{"outline", false}});

        cooker::CookSidecar Detail;
        REQUIRE(
            cooker::ParseCookSidecar(
                R"({"materials": [{"match": "Tile", "detail_normal": "tile_detail.png", "detail_uv_scale": 4}]})",
                Detail,
                Error
            )
        );
        REQUIRE(Detail.Materials.size() == 1u);
        CHECK(Detail.Materials[0].DetailNormal == "tile_detail.png");
        CHECK(Detail.Materials[0].LookFields == core::Json{{"detail_uv_scale", 4}});

        cooker::CookSidecar Empty;
        REQUIRE(cooker::ParseCookSidecar("{}", Empty, Error));
        CHECK(Empty.Materials.empty());
    }

    SECTION("malformed sidecars name the bad key") {
        CHECK(SidecarError("{").find("not valid JSON") != std::string::npos);
        CHECK(SidecarError("[]").find("must be an object") != std::string::npos);
        CHECK(SidecarError(R"({"outline_normals": 1})").find("outline_normals") != std::string::npos);
        CHECK(SidecarError(R"({"materials": {}})").find("materials") != std::string::npos);
        CHECK(SidecarError(R"({"materials": [3]})").find("materials[0]") != std::string::npos);
        CHECK(SidecarError(R"({"materials": [{"name": 3}]})").find("name") != std::string::npos);
        CHECK(
            SidecarError(R"({"materials": [{"name": "A", "match": "B"}]})").find("together with name") !=
            std::string::npos
        );
        CHECK(SidecarError(R"({"materials": [{"ramp": ["a.png"]}]})").find("ramp") != std::string::npos);
        CHECK(SidecarError(R"({"materials": [{"colour": "red"}]})").find("colour") != std::string::npos);
        CHECK(SidecarError(R"({"materials": [{}, {"role": "Tail"}]})").find("materials[1].role") != std::string::npos);
        CHECK(
            SidecarError(R"({"materials": [{"toon_params": [1, 2, 3, 4, 5]}]})").find("toon_params") !=
            std::string::npos
        );
        CHECK(SidecarError(R"({"textures": []})").find("textures") != std::string::npos);
    }
}
#endif
