#include <catch2/catch_test_macros.hpp>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

#include "TestResult.h"
#include "TestValueOf.h"
#include "plana/core/Angle.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Uuid.h"

namespace {

using plana::f32;
using plana::f64;
using plana::i32;
using plana::i64;
using plana::u32;
using plana::u64;
using plana::core::FieldCodec;
using plana::core::Json;
using plana::test::FailureMessage;

constexpr f64 Infinity = std::numeric_limits<f64>::infinity();

struct NestedBlock {
    i32 Count = 1;
};

struct FlagProbe {
    i32 Tunable = 0;
    i32 Telemetry = 0;
    i32 Transient = 0;
    NestedBlock Block;
};

const plana::core::TypeDescriptor& DescribeFlagProbe() {
    static const plana::core::TypeDescriptor Descriptor =
        plana::core::TypeBuilder<FlagProbe>()
            .Field("Tunable", &FlagProbe::Tunable)
            .Field("Telemetry", &FlagProbe::Telemetry)
            .ReadOnlyNotSaved()
            .Field("Transient", &FlagProbe::Transient)
            .Transient()
            .Field("Block.Count", &FlagProbe::Block, &NestedBlock::Count)
            .Build();
    return Descriptor;
}

struct RuntimeOnlyProbe {
    i32 Count = 0;
};

const plana::core::TypeDescriptor& DescribeRuntimeOnlyProbe() {
    static const plana::core::TypeDescriptor Descriptor =
        plana::core::TypeBuilder<RuntimeOnlyProbe>().MarkRuntimeOnly().Field("Count", &RuntimeOnlyProbe::Count).Build();
    return Descriptor;
}

struct MoveOnlyProbe {
    i32 Value = 0;
    std::unique_ptr<i32> Owned;
};

const plana::core::TypeDescriptor& DescribeMoveOnlyProbe() {
    static const plana::core::TypeDescriptor Descriptor =
        plana::core::TypeBuilder<MoveOnlyProbe>().Field("Value", &MoveOnlyProbe::Value).Build();
    return Descriptor;
}

}  // namespace

TEST_CASE("Field codecs refuse values of the wrong type or range by name", "[core][reflection]") {
    CHECK(FailureMessage(FieldCodec<bool>::FromJson(Json(1))) == "expected boolean");
    CHECK(FailureMessage(FieldCodec<i32>::FromJson(Json(1.5))) == "expected 32-bit signed integer");
    CHECK(FailureMessage(FieldCodec<u32>::FromJson(Json(1.5))) == "expected non-negative 32-bit integer");
    CHECK(FailureMessage(FieldCodec<i64>::FromJson(Json("7"))) == "expected 64-bit signed integer");
    CHECK(FailureMessage(FieldCodec<u64>::FromJson(Json(-1))) == "expected non-negative 64-bit integer");
    CHECK(FailureMessage(FieldCodec<u64>::FromJson(Json(0.5))) == "expected non-negative 64-bit integer");
    CHECK(plana::test::ValueOf(FieldCodec<u64>::FromJson(Json(u64{1} << 40u))) == (u64{1} << 40u));

    CHECK(FailureMessage(FieldCodec<plana::core::Degrees>::FromJson(Json("90"))) == "expected angle number");
    CHECK(FailureMessage(FieldCodec<plana::core::Radians>::FromJson(Json(1.0e300))) == "expected finite angle number");
    CHECK(plana::test::ValueOf(FieldCodec<plana::core::Radians>::FromJson(Json(0.5))).Value == 0.5f);

    CHECK(FailureMessage(FieldCodec<f32>::FromJson(Json(1.0e300))) == "expected finite float32 number");
    CHECK(FailureMessage(FieldCodec<f64>::FromJson(Json(true))) == "expected float64 number");
    CHECK(FailureMessage(FieldCodec<f64>::FromJson(Json(Infinity))) == "expected finite float64 number");
    CHECK(FailureMessage(FieldCodec<std::string>::FromJson(Json(3))) == "expected string");

    CHECK(
        FailureMessage(FieldCodec<plana::core::Vec2>::FromJson(Json::MakeArray({1.0}))) ==
        "expected [x, y] numeric array"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::Vec2>::FromJson(Json::MakeArray({1.0, 1.0e300}))) ==
        "expected finite [x, y] numeric array"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::Vec3>::FromJson(Json::MakeArray({1.0, 2.0}))) ==
        "expected [x, y, z] numeric array"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::Vec3>::FromJson(Json::MakeArray({1.0, 2.0, 1.0e300}))) ==
        "expected finite [x, y, z] numeric array"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::Vec4>::FromJson(Json::MakeArray({1.0, 2.0, 3.0}))) ==
        "expected [x, y, z, w] numeric array"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::Quat>::FromJson(Json("identity"))) ==
        "expected [pitch, yaw, roll] in degrees (x, y, z axes, applied yaw, then pitch, then roll); a 4-number "
        "quaternion is not accepted (convert old files with python scripts/content/migrate_scenes.py)"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::Quat>::FromJson(Json::MakeArray({0.0, 0.0, 1.0e300}))) ==
        "expected finite [pitch, yaw, roll] in degrees"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::WorldPosition64>::FromJson(Json::MakeArray({1.0, 2.0}))) ==
        "expected [x, y, z] float64 world position array"
    );
    CHECK(
        FailureMessage(FieldCodec<plana::core::WorldPosition64>::FromJson(Json::MakeArray({1.0, 2.0, Infinity}))) ==
        "expected finite float64 world coordinates"
    );
    CHECK(FailureMessage(FieldCodec<plana::core::Uuid>::FromJson(Json(42))) == "expected UUID string");
    CHECK(
        FailureMessage(FieldCodec<plana::core::Uuid>::FromJson(Json("not-a-uuid"))) ==
        "invalid UUID format (expected 8-4-4-4-12 hex)"
    );
}

TEST_CASE("A rotation written and read back comes back the same", "[core][reflection]") {
    const plana::core::Result<plana::core::Quat> First =
        FieldCodec<plana::core::Quat>::FromJson(Json::MakeArray({-36.8936, -136.5208, 12.25}));
    REQUIRE(First);
    const plana::core::Result<plana::core::Quat> Again =
        FieldCodec<plana::core::Quat>::FromJson(FieldCodec<plana::core::Quat>::ToJson(*First));
    REQUIRE(Again);
    CHECK(*Again == *First);

    CHECK_FALSE(FieldCodec<plana::core::Quat>::FromJson(Json::MakeArray({1.0, 0.0, 0.0, 0.0})));
}

TEST_CASE("Reflected patches refuse fields the context may not write", "[core][reflection]") {
    const plana::core::TypeDescriptor& Description = DescribeFlagProbe();
    FlagProbe Probe{};
    using plana::core::ErrorCode;
    using plana::core::FieldFilter;

    const plana::core::Result<void> Telemetry =
        Description.PatchFromJson(&Probe, {{"telemetry", 3}}, FieldFilter::Editable);
    REQUIRE_FALSE(Telemetry);
    CHECK(Telemetry.error().Code == ErrorCode::Refused);
    CHECK(Telemetry.error().Message == "FlagProbe.telemetry: read-only runtime field");
    CHECK(
        FailureMessage(Description.PatchFromJson(&Probe, {{"transient", 3}}, FieldFilter::Saved)) ==
        "FlagProbe.transient: transient field is not saved in files"
    );
    CHECK(
        FailureMessage(Description.PatchFromJson(&Probe, {{"telemetry", 3}}, FieldFilter::Saved)) ==
        "FlagProbe.telemetry: transient field is not saved in files"
    );
    CHECK(Probe.Telemetry == 0);
    CHECK(Probe.Transient == 0);
    CHECK(Probe.Tunable == 0);

    CHECK(
        FailureMessage(Description.PatchFromJson(&Probe, Json::MakeArray(), plana::core::FieldFilter::All)) ==
        "FlagProbe: expected JSON object"
    );
    const plana::core::Result<void> NoTarget =
        Description.PatchFromJson(nullptr, {{"tunable", 1}}, plana::core::FieldFilter::All);
    REQUIRE_FALSE(NoTarget);
    CHECK(NoTarget.error().Code == ErrorCode::Internal);
    CHECK(NoTarget.error().Message == "FlagProbe: null target instance");

    CHECK(
        FailureMessage(Description.PatchFromJson(&Probe, {{"block_count", "many"}}, plana::core::FieldFilter::All)) ==
        "FlagProbe.block_count: expected 32-bit signed integer"
    );
    REQUIRE(Description.PatchFromJson(&Probe, {{"block_count", 5}}, plana::core::FieldFilter::All));
    CHECK(Probe.Block.Count == 5);
}

TEST_CASE("Fields of a runtime-only type are transient and read-only", "[core][reflection]") {
    const plana::core::TypeDescriptor& Description = DescribeRuntimeOnlyProbe();
    using plana::core::FieldFilter;
    using plana::core::FieldFlags;
    REQUIRE(Description.Fields.size() == 1u);
    CHECK(Description.Fields[0].Flags == (FieldFlags::Transient | FieldFlags::ReadOnly));

    RuntimeOnlyProbe Probe{.Count = 4};
    CHECK(Description.ToJson(&Probe, FieldFilter::All) == Json{{"count", 4}});
    CHECK(Description.ToJson(&Probe, FieldFilter::Saved) == Json::MakeObject());
    CHECK(
        FailureMessage(Description.PatchFromJson(&Probe, {{"count", 5}}, FieldFilter::Editable)) ==
        "RuntimeOnlyProbe.count: read-only runtime field"
    );
    CHECK(Probe.Count == 4);

    const Json Schema = Description.BuildJsonSchema();
    CHECK(Schema["properties"]["count"]["readOnly"] == true);
    CHECK(Schema["properties"]["count"]["x_transient"] == true);
}

TEST_CASE("A type that cannot be copied is patched in place", "[core][reflection]") {
    const plana::core::TypeDescriptor& Description = DescribeMoveOnlyProbe();
    MoveOnlyProbe Probe{};
    REQUIRE(Description.PatchFromJson(&Probe, {{"value", 9}}, plana::core::FieldFilter::All));
    CHECK(Probe.Value == 9);
    CHECK(
        FailureMessage(Description.PatchFromJson(&Probe, {{"value", "nine"}}, plana::core::FieldFilter::All)) ==
        "MoveOnlyProbe.value: expected 32-bit signed integer"
    );
    CHECK(Probe.Value == 9);
}

namespace {

struct LimbProbe {
    f32 LengthM = 1.0f;

    static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor =
            plana::core::TypeBuilder<LimbProbe>("probe").Field("LengthM", &LimbProbe::LengthM).AtLeast(0.0).Build();
        return Descriptor;
    }
};

using LimbMap = std::unordered_map<plana::core::StringId, LimbProbe, plana::core::StringIdHasher>;

}  // namespace

namespace {

struct WheelProbe {
    f32 RadiusM = 0.5f;
    f32 SpinRadPerSec = 0.0f;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<WheelProbe>("probe")
                                                                  .Field("RadiusM", &WheelProbe::RadiusM)
                                                                  .Field("SpinRadPerSec", &WheelProbe::SpinRadPerSec)
                                                                  .Transient()
                                                                  .Build();
        return Descriptor;
    }
};

struct CartProbe {
    WheelProbe Front;
    std::vector<WheelProbe> Others;
    std::optional<WheelProbe> Spare;
    std::unordered_map<plana::core::StringId, WheelProbe, plana::core::StringIdHasher> ByName;
};

}  // namespace

TEST_CASE("A file cannot set a transient field of a value inside another", "[core][reflection]") {
    const plana::core::TypeDescriptor Cart = plana::core::TypeBuilder<CartProbe>("probe")
                                                 .Field("Front", &CartProbe::Front)
                                                 .Field("Others", &CartProbe::Others)
                                                 .Field("Spare", &CartProbe::Spare)
                                                 .Field("ByName", &CartProbe::ByName)
                                                 .Build();
    const Json Spinning{{"spin_rad_per_sec", 3.0}};
    const std::vector<Json> Files = {
        Json{{"front", Spinning}},
        Json{{"others", Json::MakeArray({Spinning})}},
        Json{{"spare", Spinning}},
        Json{{"by_name", {{"left", Spinning}}}},
    };
    for (const Json& File : Files) {
        CAPTURE(plana::core::ToCompactJsonText(File));
        CartProbe Probe{};
        CHECK(FailureMessage(Cart.PatchFromJson(&Probe, File, plana::core::FieldFilter::Saved))
                  .contains("spin_rad_per_sec: transient field"));
        CHECK(Cart.PatchFromJson(&Probe, File, plana::core::FieldFilter::All));
    }
}

TEST_CASE("Nested, name-map and optional field codecs read, write and refuse whole values", "[core][reflection]") {
    using plana::operator""_id;

    SECTION("a reflected struct is written through its own descriptor, its unnamed fields at their defaults") {
        CHECK(
            FieldCodec<LimbProbe>::ToJson(LimbProbe{.LengthM = 2.0f}, plana::core::FieldFilter::Saved) ==
            Json{{"length_m", 2.0f}}
        );
        const plana::core::Result<LimbProbe> Read = FieldCodec<LimbProbe>::FromJson(Json::MakeObject());
        REQUIRE(Read);
        CHECK(Read->LengthM == 1.0f);
        CHECK(
            FailureMessage(FieldCodec<LimbProbe>::FromJson(Json{{"length_m", -1.0f}})).find("length_m") !=
            std::string::npos
        );
        CHECK(FieldCodec<LimbProbe>::Schema()["title"] == "LimbProbe");
    }

    SECTION("a name map reads every entry and names the one it refuses") {
        const plana::core::Result<LimbMap> Read =
            FieldCodec<LimbMap>::FromJson(Json{{"arm", {{"length_m", 0.5f}}}, {"leg", Json::MakeObject()}});
        REQUIRE(Read);
        REQUIRE(Read->size() == 2u);
        CHECK(Read->at("arm"_id).LengthM == 0.5f);
        CHECK(Read->at("leg"_id).LengthM == 1.0f);
        CHECK(
            FieldCodec<LimbMap>::ToJson(*Read, plana::core::FieldFilter::Saved) ==
            Json{{"arm", {{"length_m", 0.5f}}}, {"leg", {{"length_m", 1.0f}}}}
        );
        CHECK(FailureMessage(FieldCodec<LimbMap>::FromJson(Json::MakeArray())).find("object") != std::string::npos);
        CHECK(
            FailureMessage(
                FieldCodec<LimbMap>::FromJson(Json{{"", Json::MakeObject()}})
            ).find("name cannot be empty") != std::string::npos
        );
        CHECK(
            FailureMessage(FieldCodec<LimbMap>::FromJson(Json{{"tail", {{"length_m", -2.0f}}}})).find("tail") !=
            std::string::npos
        );
        CHECK(FieldCodec<LimbMap>::Schema()["additionalProperties"]["title"] == "LimbProbe");
    }

    SECTION("writing a name-map field replaces the whole map") {
        struct BodyProbe {
            LimbMap Limbs{{"arm"_id, LimbProbe{.LengthM = 0.5f}}};
        };
        const plana::core::TypeDescriptor Description =
            plana::core::TypeBuilder<BodyProbe>("probe").Field("Limbs", &BodyProbe::Limbs).Build();
        BodyProbe Probe{};
        REQUIRE(Description.PatchFromJson(
            &Probe,
            Json{{"limbs", {{"leg", {{"length_m", 2.0f}}}}}},
            plana::core::FieldFilter::All
        ));
        REQUIRE(Probe.Limbs.size() == 1u);
        CHECK(Probe.Limbs.at("leg"_id).LengthM == 2.0f);
        REQUIRE(Description.PatchFromJson(&Probe, Json{{"limbs", Json::MakeObject()}}, plana::core::FieldFilter::All));
        CHECK(Probe.Limbs.empty());
    }

    SECTION("writing a name-map field that keeps unnamed entries adds or replaces only the named ones") {
        struct BodyProbe {
            LimbMap Limbs{{"arm"_id, LimbProbe{.LengthM = 0.5f}}};
        };
        const plana::core::TypeDescriptor Description = plana::core::TypeBuilder<BodyProbe>("probe")
                                                            .Field("Limbs", &BodyProbe::Limbs)
                                                            .KeepsUnnamedEntries()
                                                            .Build();
        BodyProbe Probe{};
        REQUIRE(Description.PatchFromJson(
            &Probe,
            Json{{"limbs", {{"leg", {{"length_m", 2.0f}}}}}},
            plana::core::FieldFilter::All
        ));
        REQUIRE(Probe.Limbs.size() == 2u);
        CHECK(Probe.Limbs.at("arm"_id).LengthM == 0.5f);
        CHECK(Probe.Limbs.at("leg"_id).LengthM == 2.0f);
        REQUIRE(Description.PatchFromJson(
            &Probe,
            Json{{"limbs", {{"arm", Json::MakeObject()}}}},
            plana::core::FieldFilter::All
        ));
        CHECK(Probe.Limbs.at("arm"_id).LengthM == 1.0f);
        CHECK_FALSE(Description.PatchFromJson(
            &Probe,
            Json{{"limbs", {{"tail", {{"length_m", -1.0f}}}}}},
            plana::core::FieldFilter::All
        ));
        CHECK(Probe.Limbs.size() == 2u);
    }

    SECTION("writing an object field that keeps unnamed entries changes only the named fields") {
        struct ArmProbe {
            f32 LengthM = 1.0f;
            f32 WidthM = 2.0f;

            [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
                static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<ArmProbe>("arm probe")
                                                                          .Field("LengthM", &ArmProbe::LengthM)
                                                                          .AtLeast(0.0)
                                                                          .Field("WidthM", &ArmProbe::WidthM)
                                                                          .Build();
                return Descriptor;
            }
        };
        struct BodyProbe {
            ArmProbe Arm{.LengthM = 3.0f, .WidthM = 4.0f};
        };
        const plana::core::TypeDescriptor Description =
            plana::core::TypeBuilder<BodyProbe>("probe").Field("Arm", &BodyProbe::Arm).KeepsUnnamedEntries().Build();
        BodyProbe Probe{};
        REQUIRE(Description.PatchFromJson(&Probe, Json{{"arm", {{"length_m", 5.0f}}}}, plana::core::FieldFilter::All));
        CHECK(Probe.Arm.LengthM == 5.0f);
        CHECK(Probe.Arm.WidthM == 4.0f);
        CHECK_FALSE(Description.PatchFromJson(
            &Probe,
            Json{{"arm", {{"width_m", 6.0f}, {"length_m", -1.0f}}}},
            plana::core::FieldFilter::All
        ));
        CHECK(Probe.Arm.WidthM == 4.0f);
    }

    SECTION("an optional value is null when empty and its value otherwise") {
        using OptionalLimb = std::optional<LimbProbe>;
        CHECK(FieldCodec<OptionalLimb>::ToJson(std::nullopt, plana::core::FieldFilter::Saved).IsNull());
        CHECK(
            FieldCodec<OptionalLimb>::ToJson(LimbProbe{.LengthM = 3.0f}, plana::core::FieldFilter::Saved) ==
            Json{{"length_m", 3.0f}}
        );
        const plana::core::Result<OptionalLimb> Empty = FieldCodec<OptionalLimb>::FromJson(Json());
        REQUIRE(Empty);
        CHECK_FALSE(Empty->has_value());
        const plana::core::Result<OptionalLimb> Held = FieldCodec<OptionalLimb>::FromJson(Json{{"length_m", 3.0f}});
        REQUIRE(Held);
        CHECK(plana::test::ValueOf(*Held).LengthM == 3.0f);
        CHECK(
            FailureMessage(FieldCodec<OptionalLimb>::FromJson(Json{{"length_m", -3.0f}})).find("length_m") !=
            std::string::npos
        );
        const Json Schema = FieldCodec<OptionalLimb>::Schema();
        CHECK(Schema["anyOf"][0]["title"] == "LimbProbe");
        CHECK(Schema["anyOf"][1]["type"] == "null");
    }
}

namespace {

struct RequiredProbe {
    std::string Path;
    i32 Count = 1;

    static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<RequiredProbe>("probe")
                                                                  .Field("Path", &RequiredProbe::Path)
                                                                  .Required()
                                                                  .Field("Count", &RequiredProbe::Count)
                                                                  .Build();
        return Descriptor;
    }
};

}  // namespace

TEST_CASE("A full read refuses a missing required field; a patch does not ask for it", "[core][reflection]") {
    CHECK(
        FailureMessage(FieldCodec<RequiredProbe>::FromJson(Json{{"count", 2}})) ==
        "RequiredProbe: missing required field 'path'"
    );
    CHECK(
        FailureMessage(FieldCodec<RequiredProbe>::FromJson(Json{{"path", Json()}})) ==
        "RequiredProbe.path: expected string"
    );
    const plana::core::Result<RequiredProbe> Read = FieldCodec<RequiredProbe>::FromJson(Json{{"path", "a"}});
    REQUIRE(Read);
    CHECK(Read->Path == "a");
    CHECK(Read->Count == 1);

    RequiredProbe Patched{.Path = "kept"};
    REQUIRE(RequiredProbe::DescribeType().PatchFromJson(&Patched, Json{{"count", 3}}, plana::core::FieldFilter::All));
    CHECK(Patched.Path == "kept");
    CHECK(Patched.Count == 3);

    Json RequiredKeys = Json::MakeArray();
    RequiredKeys.PushBack("path");
    CHECK(RequiredProbe::DescribeType().BuildJsonSchema()["required"] == RequiredKeys);
}

namespace {

enum class ProbeShape : plana::u8 {
    Box,
    Sphere,
};

struct ChoiceProbe {
    std::string Mode = "fast";
    std::optional<ProbeShape> Shape;

    static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor = plana::core::TypeBuilder<ChoiceProbe>("probe")
                                                                  .Field("Mode", &ChoiceProbe::Mode)
                                                                  .OneOf({"fast", "slow"})
                                                                  .Field("Shape", &ChoiceProbe::Shape)
                                                                  .Build();
        return Descriptor;
    }
};

}  // namespace

TEST_CASE("A OneOf string and an enum field take only their names and list them", "[core][reflection]") {
    const plana::core::Result<ChoiceProbe> Read =
        FieldCodec<ChoiceProbe>::FromJson(Json{{"mode", "slow"}, {"shape", "Sphere"}});
    REQUIRE(Read);
    CHECK(Read->Mode == "slow");
    CHECK(Read->Shape == ProbeShape::Sphere);
    CHECK(
        FailureMessage(FieldCodec<ChoiceProbe>::FromJson(Json{{"mode", "medium"}})) ==
        "ChoiceProbe.mode: unknown value 'medium' (known: fast, slow)"
    );
    CHECK(
        FailureMessage(FieldCodec<ChoiceProbe>::FromJson(Json{{"shape", "Cone"}})) ==
        "ChoiceProbe.shape: unknown name 'Cone' (known: Box, Sphere)"
    );
    const Json Schema = ChoiceProbe::DescribeType().BuildJsonSchema();
    CHECK(Schema["properties"]["mode"]["enum"].Size() == 2u);
    CHECK(Schema["properties"]["shape"]["anyOf"][0]["enum"].Size() == 2u);
}

TEST_CASE("A float at a decimal limit passes the limit again when its own JSON is written back", "[core][reflection]") {
    struct LimitProbe {
        f32 NearM = 0.01f;
        std::optional<f32> DelaySec;
    };
    const plana::core::TypeDescriptor Description = plana::core::TypeBuilder<LimitProbe>("probe")
                                                        .Field("NearM", &LimitProbe::NearM)
                                                        .Range(0.01, 0.85)
                                                        .Field("DelaySec", &LimitProbe::DelaySec)
                                                        .AtLeast(0.0)
                                                        .Build();
    LimitProbe Probe{};
    for (const f32 Limit : {0.01f, 0.85f}) {
        Probe.NearM = Limit;
        const Json Written = Description.ToJson(&Probe, plana::core::FieldFilter::All);
        LimitProbe Read{.NearM = 0.5f};
        REQUIRE(Description.PatchFromJson(&Read, Written, plana::core::FieldFilter::All));
        CHECK(Read.NearM == Limit);
    }

    const Json Schema = Description.BuildJsonSchema();
    const Json& Delay = Schema["properties"]["delay_sec"];
    CHECK_FALSE(Delay.Contains("type"));
    CHECK_FALSE(Delay.Contains("minimum"));
    CHECK(Delay["anyOf"][0]["minimum"] == 0.0);
}
