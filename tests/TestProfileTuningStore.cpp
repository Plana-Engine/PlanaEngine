#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>

#include "plana/gameplay/CameraRigSystem.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/runtime/RenderLookTuning.h"

// world::ProfileTuningStore is exercised through its real instantiations so each policy knob is
// covered by a domain that relies on it.

using Catch::Approx;
using nlohmann::json;

TEST_CASE("ProfileTuningStore strict policy: transactional load and patch", "[world][tuning]") {
    plana::physics::CharacterTuningStore Store;
    const plana::u64 InitialRevision = Store.GetRevision();
    const float DefaultWalk = Store.GetProfile("").WalkSpeedMps;
    std::string Error;

    SECTION("a bare field patch edits the default profile") {
        REQUIRE(Store.PatchFromJson(json{{"walk_speed_mps", 3.5}}, Error));
        CHECK(Store.GetProfile("default").WalkSpeedMps == Approx(3.5f));
        CHECK(Store.GetProfile("no_such_profile").WalkSpeedMps == Approx(3.5f));
        CHECK(Store.GetRevision() == InitialRevision + 1u);
    }

    SECTION("a constraint violation leaves the store untouched and names the profile") {
        const json Patch = {
            {"profiles", {{"heavy", {{"character_mass_kg", 120.0}}}, {"broken", {{"walk_speed_mps", 0.0}}}}},
        };
        REQUIRE_FALSE(Store.PatchFromJson(Patch, Error));
        CHECK(Error.find("profile 'broken'") != std::string::npos);
        CHECK_FALSE(Store.HasProfile("heavy"));
        CHECK(Store.GetProfile("").WalkSpeedMps == Approx(DefaultWalk));
        CHECK(Store.GetRevision() == InitialRevision);
    }

    SECTION("unknown envelope keys and foreign schema versions are rejected") {
        CHECK_FALSE(Store.PatchFromJson(json{{"schema_version", 1}, {"profilez", json::object()}}, Error));
        CHECK_FALSE(Store.PatchFromJson(json{{"schema_version", 2}}, Error));
        CHECK(Store.GetRevision() == InitialRevision);
    }

    SECTION("load replaces every profile and requires at least one") {
        const json Root = {
            {"schema_version", 1},
            {"default_profile", "runner"},
            {"profiles", {{"runner", {{"walk_speed_mps", 4.0}, {"sprint_speed_mps", 9.0}}}}},
        };
        REQUIRE(Store.LoadFromJson(Root, Error));
        CHECK(Store.GetDefaultProfileName() == "runner");
        CHECK_FALSE(Store.HasProfile("default"));
        CHECK(Store.GetProfile("").SprintSpeedMps == Approx(9.0f));
        CHECK(Store.GetRevision() == InitialRevision + 1u);

        const plana::u64 LoadedRevision = Store.GetRevision();
        CHECK_FALSE(Store.LoadFromJson(json{{"schema_version", 1}}, Error));
        CHECK(Store.HasProfile("runner"));
        CHECK(Store.GetRevision() == LoadedRevision);
    }

    SECTION("ToJson round-trips through LoadFromJson") {
        REQUIRE(Store.PatchFromJson(json{{"profiles", {{"heavy", {{"character_mass_kg", 120.0}}}}}}, Error));
        const json Saved = Store.ToJson();
        plana::physics::CharacterTuningStore Reloaded;
        REQUIRE(Reloaded.LoadFromJson(Saved, Error));
        CHECK(Reloaded.ToJson() == Saved);
        CHECK(Reloaded.Inspect().at("profile_count") == 2);
    }
}

TEST_CASE("ProfileTuningStore lenient policy: optional profiles and forward schema versions", "[world][tuning]") {
    plana::gameplay::CameraTuningStore Store;
    std::string Error;

    CHECK(Store.ToJson().at("schema_version") == 2);
    REQUIRE(Store.LoadFromJson(json{{"schema_version", 7}}, Error));
    CHECK(Store.HasProfile("default"));
    CHECK_FALSE(Store.PatchFromJson(json{{"schema_version", 0}}, Error));
    CHECK_FALSE(Store.PatchFromJson(json{{"arm_length_m", 0.0}}, Error));
}

TEST_CASE("ProfileTuningStore ResetFallbackOnLoad restores fields removed from the file", "[world][tuning]") {
    plana::runtime::ToonLookStore Store;
    const float DefaultThreshold = Store.GetProfile("").RampDefault.ShadowThreshold;
    std::string Error;

    REQUIRE(Store.LoadFromJson(json{{"profiles", {{"default", {{"ramp_default_shadow_threshold", 0.25}}}}}}, Error));
    CHECK(Store.GetProfile("").RampDefault.ShadowThreshold == Approx(0.25f));

    REQUIRE(Store.LoadFromJson(json{{"profiles", {{"default", json::object()}}}}, Error));
    CHECK(Store.GetProfile("").RampDefault.ShadowThreshold == Approx(DefaultThreshold));
}

TEST_CASE("ProfileTuningStore custom profile hooks carry non-reflected fields", "[world][tuning]") {
    plana::physics::VehicleTuningStore Store;
    std::string Error;

    CHECK(Store.GetDefaultProfileName() == "sports_coupe");
    // Only the default profile comes from code; named variants such as offroad_suv live only in vehicle_tuning.json.
    CHECK(Store.ToJson().at("profiles").size() == 1u);

    REQUIRE(Store.PatchFromJson(json{{"forward_gear_ratios", {3.0, 2.0, 1.0}}}, Error));
    CHECK(Store.GetProfile("").ForwardGearRatios.size() == 3u);
    CHECK(Store.ToJson().at("profiles").at("sports_coupe").at("forward_gear_ratios").size() == 3u);

    const plana::u64 Revision = Store.GetRevision();
    CHECK_FALSE(Store.PatchFromJson(json{{"forward_gear_ratios", json::array()}}, Error));
    CHECK_FALSE(Store.PatchFromJson(json{{"chassis_mass_kg", 1.0}}, Error));
    CHECK(Store.GetRevision() == Revision);
}
