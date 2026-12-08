// Locomotion variant files (tests/support/MotionVariant.h): every committed variant reads and has a baseline, a bad
// file names its mistake, and a variant's profiles and tuning patches reach the running sample.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "MotionVariant.h"
#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimationComponents.h"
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
    "Third Person Sample: every committed motion variant reads and has a baseline",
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
        CHECK(std::filesystem::exists(Path.parent_path() / (Variant->Id + ".baseline.json")));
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
            ParseText(R"({"title": "t", "flat_only": true,
                      "tuning_patches": [{"domain": "character", "fields": {"turn_speed_deg_per_sec": 450.0}}]})"),
            "softer_turn",
            Variant,
            Error
        )
    );
    CHECK(Variant.Id == "softer_turn");
    CHECK(Variant.FlatOnly);
    REQUIRE(Variant.TuningPatches.size() == 1);
    CHECK(Variant.TuningPatches[0].Profile.empty());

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
            ParseText(R"({"title": "t", "tuning_patches": [{"domain": "character"}]})"),
            "no_fields",
            Variant,
            Error
        )
    );
    CHECK(Error.find("fields") != std::string::npos);

    CHECK_FALSE(test::ReadMotionVariantFile("scene.json", Error).has_value());
    CHECK(Error.find(".variant.json") != std::string::npos);
}

TEST_CASE(
    "Third Person Sample: a motion variant sets the player's profiles and patches the profile it uses",
    "[game_project][third_person_sample][motion_variants]"
) {
    test::ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    test::MotionVariant Variant;
    std::string Error;
    REQUIRE(
        test::ParseMotionVariant(
            ParseText(R"({"title": "t",
                      "player_components": {"Animator": {"animation_graph_profile": "hybrid_o3de",
                                                         "transition_half_life_sec": 0.125},
                                            "CharacterController": {"tuning_profile": "motion_matching_o3de"}},
                      "tuning_patches": [{"domain": "character", "fields": {"turn_speed_deg_per_sec": 123.0}}]})"),
            "patched",
            Variant,
            Error
        )
    );
    INFO(Error);
    REQUIRE(test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, Error));
    world::World& World = Session.Engine.GetWorld();
    CHECK(World.TryGet<anim::AnimatorComponent>(Session.Player)->AnimationGraphProfile == "hybrid_o3de");
    CHECK(World.TryGet<anim::AnimatorComponent>(Session.Player)->TransitionHalfLifeSec == 0.125f);
    CHECK(World.TryGet<physics::CharacterControllerComponent>(Session.Player)->TuningProfile == "motion_matching_o3de");
    nlohmann::json Character;
    REQUIRE(Session.Engine.GetTuningDomainRegistry().InspectDomain("character", Character, Error));
    CHECK(Character["config"]["profiles"]["motion_matching_o3de"]["turn_speed_deg_per_sec"].get<f64>() == 123.0);

    test::MotionVariant BadComponent = Variant;
    BadComponent.PlayerComponents = ParseText(R"({"Animator": {"no_such_field": 1}})");
    CHECK_FALSE(test::ApplyMotionVariant(Session.Engine, Session.Player, BadComponent, Error));
    CHECK(Error.find("player_components") != std::string::npos);

    Variant.TuningPatches[0].Domain = "no_such_domain";
    CHECK_FALSE(test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, Error));
    CHECK(Error.find("no_such_domain") != std::string::npos);
}

#endif
