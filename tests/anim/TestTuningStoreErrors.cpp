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

[[nodiscard]] std::string GraphRefusal(std::string_view Text) {
    const plana::core::Result<plana::anim::AnimationGraph> Loaded =
        plana::anim::ParseAnimationGraph(plana::test::ParseJsonText(Text));
    REQUIRE_FALSE(Loaded);
    CHECK(Loaded.error().Code == plana::core::ErrorCode::InvalidData);
    return Loaded.error().Message;
}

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
    Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()});
    plana::anim::AnimationGraphLibrary Graphs;
    Graphs.SetFileSystem(&Vfs);
    CHECK(Graphs.GetOrLoad("engine://missing.animgraph.json") == nullptr);

    REQUIRE(Vfs.WriteTextAtomic("engine://not_json.animgraph.json", "{ not json"));
    CHECK(Graphs.GetOrLoad("engine://not_json.animgraph.json") == nullptr);
    REQUIRE(Vfs.WriteTextAtomic("engine://bad.animgraph.json", R"({"SchemaVersion": 2})"));
    CHECK(Graphs.GetOrLoad("engine://bad.animgraph.json") == nullptr);
    CHECK(Graphs.TakeNewlyReadPaths().size() == 2u);  // the two files that exist, watched for the fix
    const plana::core::Json Inspected = Graphs.Inspect();
    REQUIRE(Inspected.Size() == 3u);
    CHECK_THAT(Inspected[0].StringOr("Error"), ContainsSubstring("engine://bad.animgraph.json: "));
    CHECK_THAT(Inspected[0].StringOr("Error"), ContainsSubstring("SchemaVersion"));
    CHECK_THAT(Inspected[1].StringOr("Error"), ContainsSubstring("file not found"));
    CHECK_THAT(Inspected[2].StringOr("Error"), ContainsSubstring("is not valid JSON: parse error at line"));

    const plana::core::Json Fixed{{"BlendWeightHalfLifeSec", 0.1}};
    REQUIRE(Graphs.FromJson("engine://bad.animgraph.json", Fixed));
    const plana::core::Result<void> Refused =
        Graphs.FromJson("engine://bad.animgraph.json", plana::core::Json{{"Profiles", 1}});
    REQUIRE_FALSE(Refused);
    CHECK_THAT(Refused.error().Message, ContainsSubstring("Profiles"));
    REQUIRE(Graphs.GetOrLoad("engine://bad.animgraph.json") != nullptr);
    CHECK(Graphs.GetOrLoad("engine://bad.animgraph.json")->BlendWeightHalfLifeSec == Catch::Approx(0.1f));
    Graphs.Clear();
    CHECK_FALSE(Graphs.Contains("engine://bad.animgraph.json"));

    CHECK_THAT(
        GraphRefusal(R"({"LocomotionBlendSpace2d": 3})"),
        ContainsSubstring("LocomotionBlendSpace2d: must be an array")
    );
    CHECK_THAT(GraphRefusal(R"({"LocomotionBlendSpace2d": [{"Velocity": [0, 0]}]})"), ContainsSubstring("Clip"));
    CHECK_THAT(
        GraphRefusal(R"({"LocomotionNotifies": {}})"),
        ContainsSubstring("LocomotionNotifies: must be an array")
    );
    CHECK_THAT(GraphRefusal(R"({"States": []})"), ContainsSubstring("States: must be an object"));
    CHECK_THAT(GraphRefusal(R"({"UpperBodyLayers": []})"), ContainsSubstring("UpperBodyLayers: must be an object"));
    CHECK_THAT(
        GraphRefusal(R"({"UpperBodyLayers": {"wave": {"Clip": "engine://a/wave",
            "SpineFeather": 2}}})"),
        ContainsSubstring("SpineFeather")
    );
    CHECK_THAT(GraphRefusal(R"({"MotionMatching": {"Variants": 3}})"), ContainsSubstring("Variants"));
    CHECK_THAT(GraphRefusal(R"({"TurnAround": {"DurationSec": "long"}})"), ContainsSubstring("DurationSec"));
    CHECK_THAT(GraphRefusal(R"({"BlendWeightHalfLifeSec": -1})"), ContainsSubstring("BlendWeightHalfLifeSec"));
}

TEST_CASE("Spring bone tuning refuses bad values and names the key", "[anim][springbone][tuning]") {
    using plana::core::Json;
    CHECK_THAT(SpringBoneRefusal(Json{{"Enabled", 1}}), ContainsSubstring("Enabled"));
    CHECK_THAT(SpringBoneRefusal(Json{{"Solver", 3}}), ContainsSubstring("Solver"));
    CHECK_THAT(SpringBoneRefusal(Json{{"Substeps", 1.5}}), ContainsSubstring("Substeps"));
    CHECK_THAT(SpringBoneRefusal(Json{{"ReferenceRateHz", "fast"}}), ContainsSubstring("ReferenceRateHz"));
    CHECK_THAT(
        SpringBoneRefusal(Json{{"InertiaClampTurnRateDegPerSec", true}}),
        ContainsSubstring("InertiaClampTurnRateDegPerSec")
    );
    CHECK_THAT(SpringBoneRefusal(Json{{"Wind.Strength", "gale"}}), ContainsSubstring("Wind.Strength"));
    CHECK_THAT(SpringBoneRefusal(Json{{"Wind.Direction", {1.0, 2.0}}}), ContainsSubstring("Wind.Direction"));
}
