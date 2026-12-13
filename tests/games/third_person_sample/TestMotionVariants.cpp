// Locomotion variant files (tests/support/MotionVariant.h): every committed variant reads, a bad file names its
// mistake, and a variant's profiles and tuning patches reach the running sample.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "MotionVariant.h"
#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/core/Json.h"
#include "plana/physics/CharacterComponents.h"

#if defined(PLANA_TEST_CONTENT_DIR) && defined(PLANA_TEST_MOTION_VARIANT_DIR)

namespace {

using namespace plana;

[[nodiscard]] core::Json ParseText(std::string_view Text) {
    std::optional<core::Json> Root = core::Json::Parse(Text);
    REQUIRE(Root.has_value());
    return Root.value_or(core::Json{});
}

}  // namespace

TEST_CASE(
    "Third Person Sample: every committed motion variant reads",
    "[game_project][third_person_sample][motion_variants]"
) {
    const std::vector<std::filesystem::path> Paths = test::ListMotionVariantFiles(PLANA_TEST_MOTION_VARIANT_DIR);
    REQUIRE(Paths.size() == 4);
    for (const std::filesystem::path& Path : Paths) {
        std::string Error;
        const std::optional<test::MotionVariant> Variant = test::ReadMotionVariantFile(Path, Error);
        if (!Variant) {
            FAIL(Path.string() << ": " << Error);
            return;
        }
        CHECK_FALSE(Variant->Title.empty());
    }
}

TEST_CASE(
    "Third Person Sample: a motion variant file names its mistake",
    "[game_project][third_person_sample][motion_variants]"
) {
    test::MotionVariant Variant;
    std::string Error;

    CHECK(
        test::ParseMotionVariant(
            ParseText(
                R"({"title": "t", "flat_only": true,
                      "graph_patch": {"blend_weight_half_life_sec": 0.1}})"
            ),
            "softer_turn",
            Variant,
            Error
        )
    );
    CHECK(Variant.Id == "softer_turn");
    CHECK(Variant.FlatOnly);
    CHECK(Variant.TuningPatches.empty());
    CHECK(Variant.GraphPatch.Size() == 1);

    CHECK_FALSE(test::ParseMotionVariant(ParseText(R"({"title": "t", "flat_onyl": true})"), "typo", Variant, Error));
    CHECK(Error.find("flat_onyl") != std::string::npos);
    CHECK_FALSE(
        test::ParseMotionVariant(ParseText(R"({"title": "t", "player_components": []})"), "list", Variant, Error)
    );
    CHECK(Error.find("player_components") != std::string::npos);
    CHECK_FALSE(test::ParseMotionVariant(ParseText(R"({"flat_only": true})"), "untitled", Variant, Error));
    CHECK(Error.find("title") != std::string::npos);
    CHECK_FALSE(
        test::ParseMotionVariant(
            ParseText(R"({"title": "t", "tuning_patches": [{"domain": "animation"}]})"),
            "no_fields",
            Variant,
            Error
        )
    );
    CHECK(Error.find("fields") != std::string::npos);
    CHECK_FALSE(test::ParseMotionVariant(ParseText(R"({"title": "t", "graph_patch": []})"), "list", Variant, Error));
    CHECK(Error.find("graph_patch") != std::string::npos);

    CHECK_FALSE(test::ReadMotionVariantFile("scene.json", Error).has_value());
    CHECK(Error.find(".variant.json") != std::string::npos);
}

TEST_CASE(
    "Third Person Sample: a motion variant sets the player's fields and patches the graph it plays",
    "[game_project][third_person_sample][motion_variants][slow]"
) {
    test::ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    test::MotionVariant Variant;
    std::string Error;
    REQUIRE(
        test::ParseMotionVariant(
            ParseText(R"({"title": "t",
                      "player_components": {"AnimationGraphPlayer":
                                                {"graph": "engine://animation_graphs/humanoid_hybrid.animgraph.json"},
                                            "Animator": {"transition_half_life_sec": 0.125},
                                            "CharacterController": {"turn_speed_deg_per_sec": 123.0}},
                      "tuning_patches": [{"domain": "animation", "fields": {"lod_half_rate_distance_m": 21.0}}],
                      "graph_patch": {"blend_weight_half_life_sec": 0.25}})"),
            "patched",
            Variant,
            Error
        )
    );
    INFO(Error);
    REQUIRE(test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, Error));
    world::World& World = Session.Engine.GetWorld();
    CHECK(World.TryGet<anim::AnimationGraphPlayerComponent>(Session.Player)->Graph.GetPath() == test::HybridGraph);
    CHECK(World.TryGet<anim::AnimatorComponent>(Session.Player)->TransitionHalfLifeSec == 0.125f);
    CHECK(World.TryGet<physics::CharacterControllerComponent>(Session.Player)->TurnSpeedDegPerSec == 123.0f);
    CHECK(
        Session.Engine.GetAnimationEngine().GetAnimationGraphs().Get(test::HybridGraph)->BlendWeightHalfLifeSec == 0.25f
    );
    CHECK(World.GetTuning<anim::AnimationTuningParams>().LodHalfRateDistanceM == 21.0f);

    test::MotionVariant BadGraph = Variant;
    BadGraph.GraphPatch = ParseText(R"({"no_such_field": 1})");
    CHECK_FALSE(test::ApplyMotionVariant(Session.Engine, Session.Player, BadGraph, Error));
    CHECK(Error.find("graph_patch") != std::string::npos);

    test::MotionVariant BadComponent = Variant;
    BadComponent.PlayerComponents = ParseText(R"({"Animator": {"no_such_field": 1}})");
    CHECK_FALSE(test::ApplyMotionVariant(Session.Engine, Session.Player, BadComponent, Error));
    CHECK(Error.find("player_components") != std::string::npos);

    Variant.TuningPatches[0].Domain = "no_such_domain";
    CHECK_FALSE(test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, Error));
    CHECK(Error.find("no_such_domain") != std::string::npos);
}

#endif
