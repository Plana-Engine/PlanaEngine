#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "plana/anim/AnimationGraph.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/SurfaceType.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/world/EngineTuningStore.h"

// world::ProfileTuningStore is exercised through its real instantiations so each policy knob is
// covered by a domain that relies on it.

using Catch::Approx;
using plana::core::Json;

TEST_CASE("ProfileTuningStore strict policy: transactional load and patch", "[world][tuning]") {
    plana::physics::CharacterTuningStore Store;
    const plana::u64 InitialRevision = Store.GetRevision();
    const float DefaultRadius = Store.GetProfile("").CapsuleRadiusM;
    std::string Error;

    SECTION("a field patch edits the default profile") {
        REQUIRE(Store.PatchFromJson(Json{{"capsule_radius_m", 0.5}}, Error));
        CHECK(Store.GetProfile("default").CapsuleRadiusM == Approx(0.5f));
        CHECK(Store.GetProfile("no_such_profile").CapsuleRadiusM == Approx(0.5f));
        CHECK(Store.GetRevision() == InitialRevision + 1u);
    }

    SECTION("a field patch names another profile by argument, and only an existing one") {
        const Json Root = {
            {"schema_version", 1},
            {"profiles", {{"default", Json::MakeObject()}, {"heavy", {{"character_mass_kg", 120.0}}}}},
        };
        REQUIRE(Store.LoadFromJson(Root, Error));
        REQUIRE(Store.PatchFromJson(Json{{"capsule_radius_m", 0.4}}, Error, "heavy"));
        CHECK(Store.GetProfile("heavy").CapsuleRadiusM == Approx(0.4f));
        CHECK(Store.GetProfile("default").CapsuleRadiusM == Approx(DefaultRadius));
        CHECK_FALSE(Store.PatchFromJson(Json{{"capsule_radius_m", 0.4}}, Error, "light"));
        CHECK(Error.find("no profile 'light'") != std::string::npos);
    }

    SECTION("a constraint violation leaves the store untouched") {
        const plana::u64 Revision = Store.GetRevision();
        REQUIRE_FALSE(Store.PatchFromJson(Json{{"capsule_radius_m", 0.0}}, Error));
        CHECK(Store.GetProfile("").CapsuleRadiusM == Approx(DefaultRadius));
        CHECK(Store.GetRevision() == Revision);
    }

    SECTION("a patch takes fields only, never the file format") {
        CHECK_FALSE(Store.PatchFromJson(Json{{"profiles", {{"default", {{"capsule_radius_m", 0.5}}}}}}, Error));
        CHECK_FALSE(Store.PatchFromJson(Json{{"schema_version", 1}}, Error));
        CHECK(Store.GetRevision() == InitialRevision);
    }

    SECTION("load names the broken profile, rejects unknown keys and foreign schema versions") {
        const Json Broken = {
            {"profiles", {{"heavy", {{"character_mass_kg", 120.0}}}, {"broken", {{"capsule_radius_m", 0.0}}}}},
        };
        REQUIRE_FALSE(Store.LoadFromJson(Broken, Error));
        CHECK(Error.find("profile 'broken'") != std::string::npos);
        CHECK_FALSE(Store.HasProfile("heavy"));
        CHECK_FALSE(Store.LoadFromJson(Json{{"schema_version", 1}, {"profilez", Json::MakeObject()}}, Error));
        CHECK_FALSE(
            Store.LoadFromJson(Json{{"schema_version", 2}, {"profiles", {{"default", Json::MakeObject()}}}}, Error)
        );
        CHECK_FALSE(Store.LoadFromJson(Json{{"capsule_radius_m", 0.5}}, Error));
        CHECK(Store.GetRevision() == InitialRevision);
    }

    SECTION("load replaces every profile and requires at least one") {
        const Json Root = {
            {"schema_version", 1},
            {"default_profile", "runner"},
            {"profiles", {{"runner", {{"capsule_radius_m", 0.4}, {"jump_velocity_mps", 9.0}}}}},
        };
        REQUIRE(Store.LoadFromJson(Root, Error));
        CHECK(Store.GetDefaultProfileName() == "runner");
        CHECK_FALSE(Store.HasProfile("default"));
        CHECK(Store.GetProfile("").JumpVelocityMps == Approx(9.0f));
        CHECK(Store.GetRevision() == InitialRevision + 1u);

        const plana::u64 LoadedRevision = Store.GetRevision();
        CHECK_FALSE(Store.LoadFromJson(Json{{"schema_version", 1}}, Error));
        CHECK(Store.HasProfile("runner"));
        CHECK(Store.GetRevision() == LoadedRevision);
    }

    SECTION("ToJson round-trips through LoadFromJson") {
        const Json Root = {
            {"profiles", {{"default", Json::MakeObject()}, {"heavy", {{"character_mass_kg", 120.0}}}}},
        };
        REQUIRE(Store.LoadFromJson(Root, Error));
        const Json Saved = Store.ToJson();
        plana::physics::CharacterTuningStore Reloaded;
        REQUIRE(Reloaded.LoadFromJson(Saved, Error));
        CHECK(Reloaded.ToJson() == Saved);
        CHECK(Reloaded.Inspect().Find("profile_count")->AsI32() == 2);
    }
}

TEST_CASE("ProfileTuningStore lenient policy: optional profiles and forward schema versions", "[world][tuning]") {
    plana::gameplay::CameraTuningStore Store;
    std::string Error;

    CHECK(Store.ToJson().Find("schema_version")->AsI32() == 2);
    REQUIRE(Store.LoadFromJson(Json{{"schema_version", 7}}, Error));
    CHECK(Store.HasProfile("default"));
    CHECK_FALSE(Store.LoadFromJson(Json{{"schema_version", 0}}, Error));
    CHECK_FALSE(Store.PatchFromJson(Json{{"arm_length_m", 0.0}}, Error));
}

TEST_CASE("ProfileTuningStore ResetFallbackOnLoad restores fields removed from the file", "[world][tuning]") {
    plana::runtime::ToonTuningStore Store;
    const float DefaultThreshold = Store.GetProfile("").RampDefault.ShadowThreshold;
    std::string Error;

    REQUIRE(Store.LoadFromJson(Json{{"profiles", {{"default", {{"ramp_default_shadow_threshold", 0.25}}}}}}, Error));
    CHECK(Store.GetProfile("").RampDefault.ShadowThreshold == Approx(0.25f));

    REQUIRE(Store.LoadFromJson(Json{{"profiles", {{"default", Json::MakeObject()}}}}, Error));
    CHECK(Store.GetProfile("").RampDefault.ShadowThreshold == Approx(DefaultThreshold));
}

TEST_CASE("Tuning stores load only their file format and patch only fields", "[world][tuning]") {
    std::string Error;

    SECTION("profile stores") {
        plana::physics::CharacterTuningStore Store;
        const plana::u64 Revision = Store.GetRevision();
        CHECK_FALSE(Store.LoadFromJson(Json::MakeArray(), Error));
        CHECK_FALSE(
            Store.LoadFromJson(Json{{"schema_version", "1"}, {"profiles", {{"default", Json::MakeObject()}}}}, Error)
        );
        CHECK_FALSE(
            Store.LoadFromJson(Json{{"default_profile", ""}, {"profiles", {{"default", Json::MakeObject()}}}}, Error)
        );
        CHECK_FALSE(Store.LoadFromJson(Json{{"profiles", Json::MakeArray()}}, Error));
        CHECK_FALSE(Store.PatchFromJson(Json::MakeArray(), Error));
        CHECK(Store.GetRevision() == Revision);
    }

    SECTION("engine tuning") {
        plana::world::EngineTuningStore Store;
        REQUIRE(Store.LoadFromJson(Json{{"schema_version", 1}, {"engine", {{"simulation_speed_scale", 0.5}}}}, Error));
        CHECK(Store.GetParams().SimulationSpeedScale == Approx(0.5f));
        CHECK_FALSE(Store.LoadFromJson(Json::MakeArray(), Error));
        CHECK_FALSE(Store.LoadFromJson(Json{{"schema_version", 2}}, Error));
        CHECK_FALSE(Store.LoadFromJson(Json{{"custom", Json::MakeObject()}}, Error));
        CHECK(Error.find("custom") != std::string::npos);
        CHECK_FALSE(Store.PatchFromJson(Json::MakeArray(), Error));
        CHECK_FALSE(Store.PatchFromJson(Json{{"engine", {{"simulation_speed_scale", 1.0}}}}, Error));
        REQUIRE(Store.PatchFromJson(Json{{"simulation_speed_scale", 2.0}}, Error));
        CHECK(Store.GetParams().SimulationSpeedScale == Approx(2.0f));

        // Every change moves the revision forward, so readers caching on it see the change.
        plana::u64 Revision = Store.GetRevision();
        REQUIRE(Store.PatchFromJson(Json{{"simulation_speed_scale", 3.0}}, Error));
        CHECK(Store.GetRevision() > Revision);
        Revision = Store.GetRevision();
        Store.EditParams([](plana::world::EngineTuningParams& Params) {
            Params.SimulationSpeedScale = 4.0;
        });
        CHECK(Store.GetRevision() > Revision);
        Revision = Store.GetRevision();
        REQUIRE(Store.LoadFromJson(Json{{"schema_version", 1}}, Error));
        CHECK(Store.GetRevision() > Revision);
        Revision = Store.GetRevision();
        Store.ResetDefaults();
        CHECK(Store.GetRevision() > Revision);
        CHECK(Store.GetParams().SimulationSpeedScale == Approx(1.0f));
    }

    SECTION("physics surfaces") {
        plana::physics::SurfaceMaterialTable Table;
        REQUIRE(Table.LoadFromJson(Json{{"schema_version", 1}, {"surfaces", {{"Ice", {{"friction", 0.05}}}}}}, Error));
        CHECK(Table.Get(plana::physics::SurfaceType::Ice).Friction == Approx(0.05f));
        CHECK_FALSE(Table.LoadFromJson(Json::MakeArray(), Error));
        CHECK_FALSE(Table.LoadFromJson(Json{{"schema_version", 2}}, Error));
        CHECK_FALSE(Table.LoadFromJson(Json{{"Ice", {{"friction", 0.1}}}}, Error));
        CHECK_FALSE(Table.PatchFromJson(Json::MakeArray(), Error));
        CHECK_FALSE(Table.PatchFromJson(Json{{"surfaces", {{"Ice", {{"friction", 0.1}}}}}}, Error));
        REQUIRE(Table.PatchFromJson(Json{{"Ice", {{"friction", 0.1}}}}, Error));
        CHECK(Table.Get(plana::physics::SurfaceType::Ice).Friction == Approx(0.1f));
    }

    SECTION("animation graph") {
        plana::anim::AnimationGraphStore Store;
        CHECK_FALSE(Store.PatchFromJson(Json::MakeArray(), Error));
        CHECK_FALSE(Store.PatchFromJson(Json{{"blend_weight_half_life_sec", 0.1}}, Error, "no_such_profile"));
        CHECK(Error.find("no_such_profile") != std::string::npos);
        CHECK_FALSE(Store.PatchFromJson(Json{{"profiles", {{"default", Json::MakeObject()}}}}, Error));
        REQUIRE(Store.PatchFromJson(Json{{"blend_weight_half_life_sec", 0.1}}, Error));
        CHECK(Store.FindProfile("")->BlendWeightHalfLifeSec == Approx(0.1f));
    }
}
