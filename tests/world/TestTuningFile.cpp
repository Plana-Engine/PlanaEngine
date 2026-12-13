#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "TestTemporaryPath.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

using Catch::Approx;
using plana::core::Json;

TEST_CASE("Tuning stores load only their file format and patch only fields", "[world][tuning]") {
    SECTION("world tuning resources") {
        using plana::anim::AnimationTuningParams;
        plana::world::World Target;
        Target.RegisterTuning<AnimationTuningParams>();
        constexpr std::string_view Name = AnimationTuningParams::TuningName;
        const plana::world::TuningSlot* Domain = Target.FindTuning(Name);
        REQUIRE(Domain != nullptr);
        const auto Distance = [&Target]() {
            return Target.GetTuning<AnimationTuningParams>().LodHalfRateDistanceM;
        };

        REQUIRE(
            plana::world::ReplaceTuningFromFileJson(
                Target,
                Name,
                Json{{"schema_version", 1}, {"values", {{"lod_half_rate_distance_m", 10.0}}}}
            )
        );
        CHECK(Distance() == Approx(10.0f));
        CHECK_FALSE(plana::world::ReplaceTuningFromFileJson(Target, Name, Json::MakeArray()));
        CHECK_FALSE(plana::world::ReplaceTuningFromFileJson(Target, Name, Json{{"schema_version", 2}}));
        const plana::core::Result<void> Custom =
            plana::world::ReplaceTuningFromFileJson(Target, Name, Json{{"custom", Json::MakeObject()}});
        REQUIRE_FALSE(Custom);
        CHECK(Custom.error().Message.find("custom") != std::string::npos);
        CHECK_FALSE(Target.PatchTuning(Name, Json::MakeArray()));
        CHECK_FALSE(Target.PatchTuning(Name, Json{{"values", {{"lod_half_rate_distance_m", 12.0}}}}));
        CHECK(Distance() == Approx(10.0f));
        REQUIRE(Target.PatchTuning(Name, Json{{"lod_half_rate_distance_m", 20.0}}));
        CHECK(Distance() == Approx(20.0f));

        // Every change moves the revision forward, so readers caching on it see the change; a refused one does not.
        plana::u64 Revision = Target.GetResourceRevision<AnimationTuningParams>();
        CHECK_FALSE(Target.PatchTuning(Name, Json{{"lod_half_rate_distance_m", 0.5}}));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() == Revision);
        REQUIRE(Target.PatchTuning(Name, Json{{"lod_half_rate_distance_m", 30.0}}));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        Revision = Target.GetResourceRevision<AnimationTuningParams>();
        // A DevTools field edit only gives back the edited copy's fields; they change the values as a patch.
        const std::optional<Json> Edited = Domain->EditCopy(Target, [](void* Values) {
            static_cast<AnimationTuningParams*>(Values)->LodHalfRateDistanceM = 40.0f;
            return true;
        });
        REQUIRE(Edited.has_value());
        CHECK(Distance() == Approx(30.0f));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() == Revision);
        CHECK_FALSE(Domain->EditCopy(Target, [](void*) {
            return false;
        }));
        REQUIRE(Target.PatchTuning(Name, Edited.value_or(Json{})));
        CHECK(Distance() == Approx(40.0f));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        Revision = Target.GetResourceRevision<AnimationTuningParams>();
        // A file without the field gives it its code default.
        REQUIRE(plana::world::ReplaceTuningFromFileJson(Target, Name, Json{{"schema_version", 1}}));
        CHECK(Distance() == Approx(28.0f));
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        Revision = Target.GetResourceRevision<AnimationTuningParams>();
        REQUIRE(Target.PatchTuning(Name, Json{{"lod_half_rate_distance_m", 50.0}}));
        (void)Target.ReplaceTuning(Name, Json::MakeObject());
        CHECK(Target.GetResourceRevision<AnimationTuningParams>() > Revision);
        CHECK(Distance() == Approx(28.0f));

        // Saving writes through a mount and refuses a path that names none.
        const plana::test::ScopedTemporaryDirectory Folder("tuning_files");
        plana::platform::VirtualFileSystem Vfs;
        REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));
        REQUIRE(Target.PatchTuning(Name, Json{{"lod_half_rate_distance_m", 55.0}}));
        REQUIRE(plana::world::SaveTuningFile(Target, Name, Vfs, "engine://config/animation.json"));
        (void)Target.ReplaceTuning(Name, Json::MakeObject());
        REQUIRE(plana::world::LoadTuningFile(Target, Name, Vfs, "engine://config/animation.json"));
        CHECK(Distance() == Approx(55.0f));
        const plana::core::Result<void> Unmounted = plana::world::SaveTuningFile(Target, Name, Vfs, "animation.json");
        REQUIRE_FALSE(Unmounted);
        CHECK(Unmounted.error().Code == plana::core::ErrorCode::Refused);

        // Values outlive a cleared world and registering again keeps them.
        REQUIRE(Target.PatchTuning(Name, Json{{"lod_half_rate_distance_m", 60.0}}));
        Target.Clear();
        Target.RegisterTuning<AnimationTuningParams>();
        CHECK(Distance() == Approx(60.0f));
        CHECK(Target.GetTunings().size() == 1u);
    }
}
