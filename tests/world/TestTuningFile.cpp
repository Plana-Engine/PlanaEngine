#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/Json.h"
#include "plana/core/StringId.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

using Catch::Approx;
using plana::core::Json;

TEST_CASE("Tuning stores load only their file format and patch only fields", "[world][tuning]") {
    SECTION("world tuning resources") {
        using plana::anim::SpringBoneTuningParams;
        plana::world::World Target;
        Target.RegisterTuning<SpringBoneTuningParams>();
        constexpr std::string_view Name = SpringBoneTuningParams::TuningName;
        const plana::world::TuningSlot* Domain = Target.FindTuning(Name);
        REQUIRE(Domain != nullptr);
        const auto ReferenceRate = [&Target]() {
            return Target.GetTuning<SpringBoneTuningParams>().ReferenceRateHz;
        };

        REQUIRE(
            plana::world::ReplaceTuningFromFileJson(
                Target,
                Name,
                Json{{"schema_version", 1}, {"values", {{"reference_rate_hz", 10.0}}}}
            )
        );
        CHECK(ReferenceRate() == Approx(10.0f));
        CHECK_FALSE(plana::world::ReplaceTuningFromFileJson(Target, Name, Json::MakeArray()));
        CHECK_FALSE(plana::world::ReplaceTuningFromFileJson(Target, Name, Json{{"schema_version", 2}}));
        CHECK_FALSE(
            plana::world::ReplaceTuningFromFileJson(Target, Name, Json{{"values", {{"reference_rate_hz", 10.0}}}})
        );
        const plana::core::Result<void> Custom = plana::world::ReplaceTuningFromFileJson(
            Target,
            Name,
            Json{{"schema_version", 1}, {"custom", Json::MakeObject()}}
        );
        REQUIRE_FALSE(Custom);
        CHECK(Custom.error().Message.find("custom") != std::string::npos);
        CHECK_FALSE(Target.PatchTuning(Name, Json::MakeArray()));
        CHECK_FALSE(Target.PatchTuning(Name, Json{{"values", {{"reference_rate_hz", 12.0}}}}));
        CHECK(ReferenceRate() == Approx(10.0f));
        REQUIRE(Target.PatchTuning(Name, Json{{"reference_rate_hz", 20.0}}));
        CHECK(ReferenceRate() == Approx(20.0f));

        plana::u64 Revision = Target.GetTuningRevision<SpringBoneTuningParams>();
        CHECK_FALSE(Target.PatchTuning(Name, Json{{"reference_rate_hz", 0.5}}));
        CHECK(Target.GetTuningRevision<SpringBoneTuningParams>() == Revision);
        REQUIRE(Target.PatchTuning(Name, Json{{"reference_rate_hz", 30.0}}));
        CHECK(Target.GetTuningRevision<SpringBoneTuningParams>() > Revision);
        Revision = Target.GetTuningRevision<SpringBoneTuningParams>();
        REQUIRE(plana::world::ReplaceTuningFromFileJson(Target, Name, Json{{"schema_version", 1}}));
        CHECK(ReferenceRate() == Approx(60.0f));
        CHECK(Target.GetTuningRevision<SpringBoneTuningParams>() > Revision);
        REQUIRE(Target.PatchTuning(Name, Json{{"reference_rate_hz", 50.0}}));
        Revision = Target.GetTuningRevision<SpringBoneTuningParams>();
        REQUIRE(Target.ReplaceTuning(Name, Json::MakeObject()));
        CHECK(Target.GetTuningRevision<SpringBoneTuningParams>() > Revision);
        CHECK(ReferenceRate() == Approx(60.0f));

        const auto CheckFile = [Domain](plana::f64 RateHz) {
            return plana::world::CheckTuningFileJson(
                *Domain,
                Json{{"schema_version", 1}, {"values", {{"reference_rate_hz", RateHz}}}}
            );
        };
        CHECK(CheckFile(10.0));
        CHECK(
            plana::test::FailureMessage(CheckFile(60.0)) ==
            "'reference_rate_hz' repeats its default; a tuning file holds only changed values"
        );

        const plana::test::ScopedTemporaryDirectory Folder("tuning_files");
        plana::platform::VirtualFileSystem Vfs;
        Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()});
        REQUIRE(Target.PatchTuning(Name, Json{{"reference_rate_hz", 55.0}}));
        REQUIRE(plana::world::SaveTuningFile(Target, Name, Vfs, "engine://tuning/spring_bone.json"));
        const std::string SavedText = plana::test::ValueOf(Vfs.ReadText("engine://tuning/spring_bone.json"));
        CHECK(plana::test::ValueOf(Json::Parse(SavedText))["values"] == Json{{"reference_rate_hz", 55.0}});
        REQUIRE(Target.ReplaceTuning(Name, Json::MakeObject()));
        REQUIRE(plana::world::LoadTuningFile(Target, Name, Vfs, "engine://tuning/spring_bone.json"));
        CHECK(ReferenceRate() == Approx(55.0f));
        const plana::core::Result<void> Unmounted = plana::world::SaveTuningFile(Target, Name, Vfs, "spring_bone.json");
        REQUIRE_FALSE(Unmounted);
        CHECK(Unmounted.error().Code == plana::core::ErrorCode::Refused);

        REQUIRE(Target.PatchTuning(Name, Json{{"reference_rate_hz", 70.0}}));
        Target.Clear();
        Target.RegisterTuning<SpringBoneTuningParams>();
        CHECK(ReferenceRate() == Approx(70.0f));
        CHECK(Target.GetTunings().size() == 1u);
    }

    SECTION("old input_bindings schema version upgrades before applying") {
        using plana::operator""_id;
        plana::world::World Target;
        Target.RegisterGameTuning<plana::platform::InputBindingsParams>();

        constexpr plana::core::SchemaUpgradeStep WrapDefaultActionsV1ToV2 =
            [](Json& Root) -> plana::core::Result<void> {
            const Json* const Actions = Root.Find("actions");
            if (Actions == nullptr || !Actions->IsObject()) {
                return plana::core::Fail(plana::core::ErrorCode::InvalidData, "actions: missing");
            }
            Root["values"] = Json{{"contexts", {{"Default", {{"actions", *Actions}}}}}};
            Root.Erase("actions");
            return {};
        };
        constexpr std::array<plana::core::SchemaUpgradeStep, 1> Steps = {WrapDefaultActionsV1ToV2};

        const Json OldBindingsFile{
            {"schema_version", 1},
            {"actions", {{"flashlight", Json::MakeArray({"KeyF"})}}},
        };
        REQUIRE(
            plana::world::ReplaceTuningFromFileJson(
                Target,
                plana::platform::InputBindingsParams::TuningName,
                OldBindingsFile,
                Steps
            )
        );
        const auto& Bindings = Target.GetTuning<plana::platform::InputBindingsParams>();
        const plana::platform::InputContextBindings* Default =
            Bindings.FindContext(plana::platform::DefaultInputContext);
        REQUIRE(Default != nullptr);
        const auto Flashlight = Default->Actions.find("flashlight"_id);
        REQUIRE(Flashlight != Default->Actions.end());
        CHECK(Flashlight->second.Keys == std::vector<plana::platform::KeyCode>{plana::platform::KeyCode::KeyF});
    }

    SECTION("a file of named entries holds only those that differ from the defaults") {
        plana::world::World Target;
        Target.RegisterGameTuning<plana::platform::InputBindingsParams>();
        constexpr std::string_view Name = plana::platform::InputBindingsParams::TuningName;
        const Json Contexts{{"Driving", {{"actions", {{"brake", Json::MakeArray({"Space"})}}}}}};
        REQUIRE(Target.PatchTuning(Name, Json{{"contexts", Contexts}}));
        const Json Written = plana::world::TuningFileJson(Target, Name)["values"]["contexts"];
        CHECK(Written.Size() == 1u);
        CHECK(Written.Contains("Driving"));

        const Json Before = Target.TuningToJson(Name, plana::core::FieldFilter::InFile);
        REQUIRE(plana::world::ReplaceTuningFromFileJson(Target, Name, plana::world::TuningFileJson(Target, Name)));
        CHECK(Target.TuningToJson(Name, plana::core::FieldFilter::InFile) == Before);
    }
}
