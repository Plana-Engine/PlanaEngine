#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>
#include <string_view>

#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

using Catch::Matchers::ContainsSubstring;

namespace {

// The message the graph document Text is refused with.
[[nodiscard]] std::string GraphRefusal(std::string_view Text) {
    const plana::core::Result<plana::anim::AnimationGraph> Loaded =
        plana::anim::ParseAnimationGraph(plana::test::ParseJsonText(Text));
    REQUIRE_FALSE(Loaded);
    CHECK(Loaded.error().Code == plana::core::ErrorCode::InvalidData);
    return Loaded.error().Message;
}

// Patches a fresh spring_bone tuning resource and returns the message it is refused with.
[[nodiscard]] std::string SpringBoneRefusal(const plana::core::Json& Patch) {
    plana::world::World Tunings;
    Tunings.RegisterTuning<plana::anim::SpringBoneTuningParams>();
    const plana::core::Result<void> Patched = Tunings.PatchTuning("spring_bone", Patch);
    REQUIRE_FALSE(Patched);
    CHECK(Patched.error().Code == plana::core::ErrorCode::InvalidData);
    return Patched.error().Message;
}

}  // namespace

TEST_CASE("Animation graph files refuse bad content and name where it is", "[anim][tuning]") {
    const plana::test::ScopedTemporaryDirectory Folder("animation_graph_files");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));
    plana::anim::AnimationGraphLibrary Graphs;
    Graphs.SetFileSystem(&Vfs);
    CHECK(Graphs.Get("engine://missing.animgraph.json") == nullptr);

    REQUIRE(Vfs.WriteTextAtomic("engine://not_json.animgraph.json", "{ not json"));
    CHECK(Graphs.Get("engine://not_json.animgraph.json") == nullptr);
    REQUIRE(Vfs.WriteTextAtomic("engine://bad.animgraph.json", R"({"schema_version": 2})"));
    CHECK(Graphs.Get("engine://bad.animgraph.json") == nullptr);
    CHECK(Graphs.TakeNewlyReadPaths().size() == 2u);  // the two files that exist, watched for the fix
    const plana::core::Json Inspected = Graphs.Inspect();
    REQUIRE(Inspected.Size() == 3u);
    CHECK_THAT(Inspected[0].StringOr("error"), ContainsSubstring("engine://bad.animgraph.json: "));
    CHECK_THAT(Inspected[0].StringOr("error"), ContainsSubstring("schema_version"));
    CHECK_THAT(Inspected[1].StringOr("error"), ContainsSubstring("file not found"));
    CHECK_THAT(Inspected[2].StringOr("error"), ContainsSubstring("malformed JSON"));

    // A fixed document takes the failed one's place; a bad one after it leaves the graph as it was.
    const plana::core::Json Fixed{{"blend_weight_half_life_sec", 0.1}};
    REQUIRE(Graphs.FromJson("engine://bad.animgraph.json", Fixed));
    const plana::core::Result<void> Refused =
        Graphs.FromJson("engine://bad.animgraph.json", plana::core::Json{{"profiles", 1}});
    REQUIRE_FALSE(Refused);
    CHECK_THAT(Refused.error().Message, ContainsSubstring("profiles"));
    REQUIRE(Graphs.Get("engine://bad.animgraph.json") != nullptr);
    CHECK(Graphs.Get("engine://bad.animgraph.json")->BlendWeightHalfLifeSec == Catch::Approx(0.1f));
    Graphs.Clear();
    CHECK_FALSE(Graphs.Contains("engine://bad.animgraph.json"));

    CHECK_THAT(
        GraphRefusal(R"({"locomotion_blend_space_2d": 3})"),
        ContainsSubstring("locomotion_blend_space_2d must be an array")
    );
    CHECK_THAT(GraphRefusal(R"({"locomotion_blend_space_2d": [{"velocity": [0, 0]}]})"), ContainsSubstring("clip"));
    CHECK_THAT(
        GraphRefusal(R"({"locomotion_notifies": {}})"),
        ContainsSubstring("locomotion_notifies must be an array")
    );
    CHECK_THAT(GraphRefusal(R"({"states": []})"), ContainsSubstring("states must be an object"));
    CHECK_THAT(GraphRefusal(R"({"upper_body_layers": []})"), ContainsSubstring("upper_body_layers must be an object"));
    CHECK_THAT(
        GraphRefusal(R"({"upper_body_layers": {"wave": {"clip": "engine://a/wave",
            "spine_feather": 2}}})"),
        ContainsSubstring("spine_feather")
    );
    CHECK_THAT(GraphRefusal(R"({"motion_matching": {"variants": 3}})"), ContainsSubstring("variants"));
    CHECK_THAT(GraphRefusal(R"({"turn_around": {"duration_sec": "long"}})"), ContainsSubstring("duration_sec"));
    CHECK_THAT(GraphRefusal(R"({"blend_weight_half_life_sec": -1})"), ContainsSubstring("blend_weight_half_life_sec"));
}

TEST_CASE("Spring bone tuning refuses bad values and names the key", "[anim][springbone][tuning]") {
    using plana::core::Json;
    CHECK_THAT(SpringBoneRefusal(Json{{"enabled", 1}}), ContainsSubstring("enabled"));
    CHECK_THAT(SpringBoneRefusal(Json{{"solver", 3}}), ContainsSubstring("solver"));
    CHECK_THAT(SpringBoneRefusal(Json{{"substeps", 1.5}}), ContainsSubstring("substeps"));
    CHECK_THAT(SpringBoneRefusal(Json{{"reference_rate_hz", "fast"}}), ContainsSubstring("reference_rate_hz"));
    CHECK_THAT(
        SpringBoneRefusal(Json{{"inertia_clamp_turn_rate_deg_per_sec", true}}),
        ContainsSubstring("inertia_clamp_turn_rate_deg_per_sec")
    );
    CHECK_THAT(SpringBoneRefusal(Json{{"wind_strength", "gale"}}), ContainsSubstring("wind_strength"));
    CHECK_THAT(SpringBoneRefusal(Json{{"wind_direction", {1.0, 2.0}}}), ContainsSubstring("wind_direction"));
}
