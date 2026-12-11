#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>
#include <string_view>

#include "TestTemporaryPath.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"

using Catch::Matchers::ContainsSubstring;

namespace {

// Loads Text into a fresh graph store and returns the message it is refused with.
[[nodiscard]] std::string GraphRefusal(std::string_view Text) {
    plana::anim::AnimationGraphStore Store;
    const plana::core::Result<void> Loaded = Store.FromJsonText(Text);
    REQUIRE_FALSE(Loaded);
    CHECK(Loaded.error().Code == plana::core::ErrorCode::InvalidData);
    return Loaded.error().Message;
}

// Patches a fresh spring bone store and returns the message it is refused with.
[[nodiscard]] std::string SpringBoneRefusal(const plana::core::Json& Patch) {
    plana::anim::SpringBoneTuningStore Store;
    const plana::core::Result<void> Patched = Store.PatchFromJson(Patch);
    REQUIRE_FALSE(Patched);
    CHECK(Patched.error().Code == plana::core::ErrorCode::InvalidData);
    return Patched.error().Message;
}

}  // namespace

TEST_CASE("Animation graph files refuse bad content and name where it is", "[anim][tuning]") {
    const plana::test::ScopedTemporaryDirectory Folder("animation_graph_files");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));
    plana::anim::AnimationGraphStore Store;
    const plana::core::Result<void> Missing = Store.LoadFromFile(Vfs, "engine://config/missing_graph.json");
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == plana::core::ErrorCode::NotFound);

    REQUIRE(Vfs.WriteTextAtomic("engine://config/bad_graph.json", R"({"profiles": {}})"));
    const plana::core::Result<void> Bad = Store.LoadFromFile(Vfs, "engine://config/bad_graph.json");
    REQUIRE_FALSE(Bad);
    CHECK(Bad.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK_THAT(Bad.error().Message, ContainsSubstring("engine://config/bad_graph.json: "));

    // Saving goes through a mount; a path that names none is refused.
    REQUIRE(Store.SaveToFile(Vfs, "engine://config/saved_graph.json"));
    CHECK(Vfs.Exists("engine://config/saved_graph.json"));
    const plana::core::Result<void> Unmounted = Store.SaveToFile(Vfs, "saved_graph.json");
    REQUIRE_FALSE(Unmounted);
    CHECK(Unmounted.error().Code == plana::core::ErrorCode::Refused);

    CHECK_THAT(GraphRefusal("{ not json"), ContainsSubstring("not valid JSON"));
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"locomotion_blend_space_2d": 3}}})"),
        ContainsSubstring("locomotion_blend_space_2d must be an array")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"locomotion_blend_space_2d": [{"velocity": [0, 0]}]}}})"),
        ContainsSubstring("clip")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"locomotion_notifies": {}}}})"),
        ContainsSubstring("locomotion_notifies must be an array")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"states": []}}})"),
        ContainsSubstring("states must be an object")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"upper_body_layers": []}}})"),
        ContainsSubstring("upper_body_layers must be an object")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"upper_body_layers": {"wave": {"clip": "engine://a/wave",
            "spine_feather": 2}}}}})"),
        ContainsSubstring("spine_feather")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"motion_matching": {"variants": 3}}}})"),
        ContainsSubstring("variants")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"turn_around": {"duration_sec": "long"}}}})"),
        ContainsSubstring("duration_sec")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {"blend_weight_half_life_sec": -1}}})"),
        ContainsSubstring("blend_weight_half_life_sec")
    );
    CHECK_THAT(
        GraphRefusal(R"({"profiles": {"default": {}}, "default_profile": "missing"})"),
        ContainsSubstring("default_profile 'missing'")
    );
}

TEST_CASE("Spring bone tuning refuses bad values and names the key", "[anim][springbone][tuning]") {
    using plana::core::Json;
    CHECK_THAT(SpringBoneRefusal(Json{{"enabled", 1}}), ContainsSubstring("'enabled' must be a boolean"));
    CHECK_THAT(SpringBoneRefusal(Json{{"solver", 3}}), ContainsSubstring("'solver' must be an object"));
    CHECK_THAT(SpringBoneRefusal(Json{{"multipliers", 3}}), ContainsSubstring("'multipliers' must be an object"));
    CHECK_THAT(SpringBoneRefusal(Json{{"wind", 3}}), ContainsSubstring("'wind' must be an object"));
    CHECK_THAT(
        SpringBoneRefusal(Json{{"solver", {{"substeps", 1.5}}}}),
        ContainsSubstring("'solver.substeps' must be an integer")
    );
    CHECK_THAT(
        SpringBoneRefusal(Json{{"solver", {{"reference_rate_hz", "fast"}}}}),
        ContainsSubstring("'solver.reference_rate_hz' must be a number")
    );
    CHECK_THAT(
        SpringBoneRefusal(Json{{"multipliers", {{"stiffness", "stiff"}}}}),
        ContainsSubstring("'multipliers.stiffness' must be a number")
    );
    CHECK_THAT(
        SpringBoneRefusal(Json{{"inertia", {{"clamp_turn_rate_deg_per_sec", true}}}}),
        ContainsSubstring("'inertia.clamp_turn_rate_deg_per_sec' must be a number")
    );
    CHECK_THAT(
        SpringBoneRefusal(Json{{"wind", {{"strength", "gale"}}}}),
        ContainsSubstring("'wind.strength' must be a number")
    );
    // The first bad key is the one reported.
    CHECK_THAT(
        SpringBoneRefusal(Json{{"wind", {{"direction", {1.0, 2.0}}, {"strength", "gale"}}}}),
        ContainsSubstring("'wind.direction' must be an array of 3 numbers")
    );

    plana::anim::SpringBoneTuningStore Store;
    const plana::test::ScopedTemporaryDirectory Folder("spring_bone_files");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));
    REQUIRE(Store.SaveToFile(Vfs, "engine://config/spring_bone.json"));
    const plana::core::Result<void> Unmounted = Store.SaveToFile(Vfs, "spring_bone.json");
    REQUIRE_FALSE(Unmounted);
    CHECK(Unmounted.error().Code == plana::core::ErrorCode::Refused);

    const plana::core::Result<void> NotObject = Store.FromJson(Json::MakeArray());
    REQUIRE_FALSE(NotObject);
    CHECK_THAT(NotObject.error().Message, ContainsSubstring("root must be a JSON object"));
}
