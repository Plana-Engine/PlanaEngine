#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

using plana::operator""_id;

// world::ProfileTuningStore is exercised through its real instantiations so each policy knob is
// covered by a domain that relies on it.

using Catch::Approx;
using plana::core::Json;

TEST_CASE("ProfileTuningStore strict policy: transactional load and patch", "[world][tuning]") {
    plana::physics::CharacterTuningStore Store;
    const plana::u64 InitialRevision = Store.GetRevision();
    const float DefaultRadius = Store.GetProfile({}).CapsuleRadiusM;

    SECTION("a field patch edits the default profile") {
        REQUIRE(Store.PatchFromJson(Json{{"capsule_radius_m", 0.5}}));
        CHECK(Store.GetProfile("default"_id).CapsuleRadiusM == Approx(0.5f));
        CHECK(Store.GetProfile("no_such_profile"_id).CapsuleRadiusM == Approx(0.5f));
        CHECK(Store.GetRevision() == InitialRevision + 1u);
    }

    SECTION("a field patch names another profile by argument, and only an existing one") {
        const Json Root = {
            {"schema_version", 1},
            {"profiles", {{"default", Json::MakeObject()}, {"heavy", {{"character_mass_kg", 120.0}}}}},
        };
        REQUIRE(Store.FromJson(Root));
        REQUIRE(Store.PatchFromJson(Json{{"capsule_radius_m", 0.4}}, "heavy"_id));
        CHECK(Store.GetProfile("heavy"_id).CapsuleRadiusM == Approx(0.4f));
        CHECK(Store.GetProfile("default"_id).CapsuleRadiusM == Approx(DefaultRadius));
        const plana::core::Result<void> Light = Store.PatchFromJson(Json{{"capsule_radius_m", 0.4}}, "light"_id);
        REQUIRE_FALSE(Light);
        CHECK(Light.error().Code == plana::core::ErrorCode::NotFound);
        CHECK(Light.error().Message.find("no profile 'light'") != std::string::npos);
    }

    SECTION("a constraint violation leaves the store untouched") {
        const plana::u64 Revision = Store.GetRevision();
        REQUIRE_FALSE(Store.PatchFromJson(Json{{"capsule_radius_m", 0.0}}));
        CHECK(Store.GetProfile({}).CapsuleRadiusM == Approx(DefaultRadius));
        CHECK(Store.GetRevision() == Revision);
    }

    SECTION("a patch takes fields only, never the file format") {
        CHECK_FALSE(Store.PatchFromJson(Json{{"profiles", {{"default", {{"capsule_radius_m", 0.5}}}}}}));
        CHECK_FALSE(Store.PatchFromJson(Json{{"schema_version", 1}}));
        CHECK(Store.GetRevision() == InitialRevision);
    }

    SECTION("save writes through a mount and refuses a path that names none") {
        const plana::test::ScopedTemporaryDirectory Folder("profile_tuning_files");
        plana::platform::VirtualFileSystem Vfs;
        REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));
        REQUIRE(Store.SaveToFile(Vfs, "engine://config/character.json"));
        REQUIRE(Store.LoadFromFile(Vfs, "engine://config/character.json"));
        const plana::core::Result<void> Unmounted = Store.SaveToFile(Vfs, "character.json");
        REQUIRE_FALSE(Unmounted);
        CHECK(Unmounted.error().Code == plana::core::ErrorCode::Refused);
    }

    SECTION("load names the broken profile, rejects unknown keys and foreign schema versions") {
        const Json Broken = {
            {"profiles", {{"heavy", {{"character_mass_kg", 120.0}}}, {"broken", {{"capsule_radius_m", 0.0}}}}},
        };
        const plana::core::Result<void> Refused = Store.FromJson(Broken);
        REQUIRE_FALSE(Refused);
        CHECK(Refused.error().Message.find("profile 'broken'") != std::string::npos);
        CHECK_FALSE(Store.HasProfile("heavy"_id));
        CHECK_FALSE(Store.FromJson(Json{{"schema_version", 1}, {"profilez", Json::MakeObject()}}));
        CHECK_FALSE(Store.FromJson(Json{{"schema_version", 2}, {"profiles", {{"default", Json::MakeObject()}}}}));
        CHECK_FALSE(Store.FromJson(Json{{"capsule_radius_m", 0.5}}));
        CHECK(Store.GetRevision() == InitialRevision);
    }

    SECTION("load replaces every profile and requires at least one") {
        const Json Root = {
            {"schema_version", 1},
            {"default_profile", "runner"},
            {"profiles", {{"runner", {{"capsule_radius_m", 0.4}, {"jump_velocity_mps", 9.0}}}}},
        };
        REQUIRE(Store.FromJson(Root));
        CHECK(Store.GetDefaultProfileName() == "runner"_id);
        CHECK_FALSE(Store.HasProfile("default"_id));
        CHECK(Store.GetProfile({}).JumpVelocityMps == Approx(9.0f));
        CHECK(Store.GetRevision() == InitialRevision + 1u);

        const plana::u64 LoadedRevision = Store.GetRevision();
        CHECK_FALSE(Store.FromJson(Json{{"schema_version", 1}}));
        CHECK(Store.HasProfile("runner"_id));
        CHECK(Store.GetRevision() == LoadedRevision);
    }

    SECTION("ToJson round-trips through FromJson") {
        const Json Root = {
            {"profiles", {{"default", Json::MakeObject()}, {"heavy", {{"character_mass_kg", 120.0}}}}},
        };
        REQUIRE(Store.FromJson(Root));
        const Json Saved = Store.ToJson();
        plana::physics::CharacterTuningStore Reloaded;
        REQUIRE(Reloaded.FromJson(Saved));
        CHECK(Reloaded.ToJson() == Saved);
        CHECK(Reloaded.Inspect().Find("profile_count")->AsI32() == 2);
    }
}

TEST_CASE("ProfileTuningStore lenient policy: optional profiles and forward schema versions", "[world][tuning]") {
    plana::gameplay::CameraTuningStore Store;

    CHECK(Store.ToJson().Find("schema_version")->AsI32() == 2);
    REQUIRE(Store.FromJson(Json{{"schema_version", 7}}));
    CHECK(Store.HasProfile("default"_id));
    CHECK_FALSE(Store.FromJson(Json{{"schema_version", 0}}));
    CHECK_FALSE(Store.PatchFromJson(Json{{"arm_length_m", 0.0}}));
}

TEST_CASE("ProfileTuningStore ResetFallbackOnLoad restores fields removed from the file", "[world][tuning]") {
    plana::runtime::ToonTuningStore Store;
    const float DefaultThreshold = Store.GetProfile({}).RampDefault.ShadowThreshold;

    REQUIRE(Store.FromJson(Json{{"profiles", {{"default", {{"ramp_default_shadow_threshold", 0.25}}}}}}));
    CHECK(Store.GetProfile({}).RampDefault.ShadowThreshold == Approx(0.25f));

    REQUIRE(Store.FromJson(Json{{"profiles", {{"default", Json::MakeObject()}}}}));
    CHECK(Store.GetProfile({}).RampDefault.ShadowThreshold == Approx(DefaultThreshold));
}

TEST_CASE("Tuning stores load only their file format and patch only fields", "[world][tuning]") {
    SECTION("profile stores") {
        plana::physics::CharacterTuningStore Store;
        const plana::u64 Revision = Store.GetRevision();
        CHECK_FALSE(Store.FromJson(Json::MakeArray()));
        CHECK_FALSE(Store.FromJson(Json{{"schema_version", "1"}, {"profiles", {{"default", Json::MakeObject()}}}}));
        CHECK_FALSE(Store.FromJson(Json{{"default_profile", ""}, {"profiles", {{"default", Json::MakeObject()}}}}));
        CHECK_FALSE(Store.FromJson(Json{{"profiles", Json::MakeArray()}}));
        CHECK_FALSE(Store.PatchFromJson(Json::MakeArray()));
        CHECK(Store.GetRevision() == Revision);
    }

    SECTION("world tuning resources") {
        using plana::anim::AnimationTuningParams;
        plana::world::World Target;
        Target.RegisterTuning<AnimationTuningParams>();
        plana::world::TuningDomainRegistry Domains;
        plana::world::RegisterWorldTuningDomains(Domains, Target);
        const plana::world::TuningDomainEntry* Domain = Domains.Find(AnimationTuningParams::TuningName);
        REQUIRE(Domain != nullptr);
        CHECK_FALSE(Domain->HasProfiles);
        const auto Distance = [&Target]() {
            return Target.GetTuning<AnimationTuningParams>().LodHalfRateDistanceM;
        };

        REQUIRE(
            Domain->FromJsonFunction(Json{{"schema_version", 1}, {"values", {{"lod_half_rate_distance_m", 10.0}}}})
        );
        CHECK(Distance() == Approx(10.0f));
        CHECK_FALSE(Domain->FromJsonFunction(Json::MakeArray()));
        CHECK_FALSE(Domain->FromJsonFunction(Json{{"schema_version", 2}}));
        const plana::core::Result<void> Custom = Domain->FromJsonFunction(Json{{"custom", Json::MakeObject()}});
        REQUIRE_FALSE(Custom);
        CHECK(Custom.error().Message.find("custom") != std::string::npos);
        CHECK_FALSE(Domain->PatchFromJsonFunction(Json::MakeArray(), {}));
        CHECK_FALSE(Domain->PatchFromJsonFunction(Json{{"values", {{"lod_half_rate_distance_m", 12.0}}}}, {}));
        CHECK(Distance() == Approx(10.0f));
        REQUIRE(Domain->PatchFromJsonFunction(Json{{"lod_half_rate_distance_m", 20.0}}, {}));
        CHECK(Distance() == Approx(20.0f));

        // Every change moves the revision forward, so readers caching on it see the change; a refused one does not.
        plana::u64 Revision = Target.GetResourceRevision<AnimationTuningParams>();
        CHECK_FALSE(Domain->PatchFromJsonFunction(Json{{"lod_half_rate_distance_m", 0.5}}, {}));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() == Revision);
        REQUIRE(Domain->PatchFromJsonFunction(Json{{"lod_half_rate_distance_m", 30.0}}, {}));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        Revision = Target.GetResourceRevision<AnimationTuningParams>();
        CHECK(Domain->EditProfileFunction({}, [](void* Values) {
            static_cast<AnimationTuningParams*>(Values)->LodHalfRateDistanceM = 40.0f;
            return true;
        }));
        CHECK(Distance() == Approx(40.0f));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        Revision = Target.GetResourceRevision<AnimationTuningParams>();
        // A file without the field gives it its code default.
        REQUIRE(Domain->FromJsonFunction(Json{{"schema_version", 1}}));
        CHECK(Distance() == Approx(28.0f));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        Revision = Target.GetResourceRevision<AnimationTuningParams>();
        REQUIRE(Domain->PatchFromJsonFunction(Json{{"lod_half_rate_distance_m", 50.0}}, {}));
        Domain->ResetToDefaultsFunction();
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        CHECK(Distance() == Approx(28.0f));

        // Values outlive a cleared world and registering again keeps them.
        REQUIRE(Domain->PatchFromJsonFunction(Json{{"lod_half_rate_distance_m", 60.0}}, {}));
        Target.Clear();
        Target.RegisterTuning<AnimationTuningParams>();
        CHECK(Distance() == Approx(60.0f));
        CHECK(Target.GetTunings().size() == 1u);
    }

    SECTION("physics surfaces") {
        plana::physics::SurfaceMaterialTable Table;
        REQUIRE(Table.FromJson(Json{{"schema_version", 1}, {"surfaces", {{"Ice", {{"friction", 0.05}}}}}}));
        CHECK(Table.Get(plana::physics::SurfaceType::Ice).Friction == Approx(0.05f));
        CHECK_FALSE(Table.FromJson(Json::MakeArray()));
        CHECK_FALSE(Table.FromJson(Json{{"schema_version", 2}}));
        CHECK_FALSE(Table.FromJson(Json{{"Ice", {{"friction", 0.1}}}}));
        CHECK_FALSE(Table.PatchFromJson(Json::MakeArray()));
        CHECK_FALSE(Table.PatchFromJson(Json{{"surfaces", {{"Ice", {{"friction", 0.1}}}}}}));
        REQUIRE(Table.PatchFromJson(Json{{"Ice", {{"friction", 0.1}}}}));
        CHECK(Table.Get(plana::physics::SurfaceType::Ice).Friction == Approx(0.1f));
    }

    SECTION("animation graph") {
        plana::anim::AnimationGraphStore Store;
        CHECK_FALSE(Store.PatchFromJson(Json::MakeArray()));
        const plana::core::Result<void> Missing =
            Store.PatchFromJson(Json{{"blend_weight_half_life_sec", 0.1}}, "no_such_profile");
        REQUIRE_FALSE(Missing);
        CHECK(Missing.error().Code == plana::core::ErrorCode::NotFound);
        CHECK(Missing.error().Message.find("no_such_profile") != std::string::npos);
        CHECK_FALSE(Store.PatchFromJson(Json{{"profiles", {{"default", Json::MakeObject()}}}}));
        REQUIRE(Store.PatchFromJson(Json{{"blend_weight_half_life_sec", 0.1}}));
        CHECK(Store.FindProfile("")->BlendWeightHalfLifeSec == Approx(0.1f));
    }
}
