// Helpers that replaced copy-pasted code (one owner each): ASCII case folding, quaternion math, tolerant JSON reads,
// clip key search, atomic file writes, and the toon shading values shared by the look profile and the render settings.

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/anim/ClipChannels.h"
#include "plana/core/AsciiText.h"
#include "plana/core/JsonRead.h"
#include "plana/core/Math.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/RenderLookTuning.h"

using namespace plana;
using Catch::Approx;

TEST_CASE("ASCII case folding lowers letters only and keeps UTF-8 names intact", "[core]") {
    CHECK(core::ToLowerAscii(".VMD") == ".vmd");
    CHECK(core::ToLowerAscii("Warn") == "warn");
    CHECK(core::ToLowerAscii("\xE5\x8F\xB3\xE8\xB6\xB3IK") == "\xE5\x8F\xB3\xE8\xB6\xB3ik");
    CHECK(core::ToLowerAsciiLettersAndDigits("Left_Upper-Arm 2") == "leftupperarm2");
    CHECK(core::ToLowerAsciiLettersAndDigits("\xE5\x8F\xB3") == "");
    CHECK(core::ToLowerAscii('Z') == 'z');
    CHECK_FALSE(core::IsAsciiLetterOrDigit('_'));
}

TEST_CASE("Shared quaternion helpers take the short arc, clamp, and survive bad input", "[core][math]") {
    const core::Quat Identity{1.0f, 0.0f, 0.0f, 0.0f};
    const core::Quat Turn = glm::angleAxis(glm::radians(90.0f), core::Vec3{0.0f, 1.0f, 0.0f});

    // -Turn is the same rotation: the midpoint must still be a 45 degree turn, not a long way round.
    const core::Quat Half = core::SlerpShortest(Identity, -Turn, 0.5f);
    CHECK(std::abs(glm::dot(Half, glm::angleAxis(glm::radians(45.0f), core::Vec3{0.0f, 1.0f, 0.0f}))) == Approx(1.0f));
    CHECK(std::abs(glm::dot(core::SlerpShortest(Identity, Turn, 2.0f), Turn)) == Approx(1.0f));
    CHECK(std::abs(glm::dot(core::SlerpShortest(Identity, Turn, -1.0f), Identity)) == Approx(1.0f));

    const f32 Nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(core::SafeNormalizeQuat(core::Quat{Nan, 0.0f, 0.0f, 0.0f}) == Identity);
    CHECK(core::SafeNormalizeQuat(core::Quat{0.0f, 0.0f, 0.0f, 0.0f}) == Identity);
    CHECK(glm::length(core::SafeNormalizeQuat(core::Quat{2.0f, 0.0f, 0.0f, 0.0f})) == Approx(1.0f));

    // Scale and a mirrored axis are removed; zero scale gives identity.
    core::Mat4 Matrix = glm::mat4_cast(Turn) * glm::scale(core::Mat4{1.0f}, core::Vec3{-2.0f, 3.0f, 0.5f});
    Matrix[3] = core::Vec4{5.0f, 6.0f, 7.0f, 1.0f};
    const core::Quat Extracted = core::ExtractRotation(Matrix);
    CHECK(glm::length(Extracted) == Approx(1.0f));
    CHECK(glm::determinant(glm::mat3_cast(Extracted)) == Approx(1.0f));
    CHECK(core::ExtractRotation(glm::scale(core::Mat4{1.0f}, core::Vec3{0.0f, 1.0f, 1.0f})) == Identity);
    CHECK(std::abs(glm::dot(core::ExtractRotation(glm::mat4_cast(Turn)), Turn)) == Approx(1.0f));
}

TEST_CASE("Tolerant JSON reads fall back to defaults for missing, mistyped, or non-finite values", "[core][json]") {
    const nlohmann::json Object{
        {"name", "hair"},
        {"weight", 0.25},
        {"count", 3},
        {"flag", true},
        {"wrong", "text"},
        {"indices", {0, 5, -1, 2, "x", 9}},
    };
    CHECK(core::JsonStringOr(Object, "name") == "hair");
    CHECK(core::JsonStringOr(Object, "weight", "fallback") == "fallback");
    CHECK(core::JsonFloatOr(Object, "weight", 1.0f) == Approx(0.25f));
    CHECK(core::JsonFloatOr(Object, "wrong", 1.0f) == Approx(1.0f));
    CHECK(core::JsonFloatOr(nlohmann::json{{"big", 1e300}}, "big", 7.0f) == Approx(7.0f));
    CHECK(core::JsonIntOr(Object, "count", -1) == 3);
    CHECK(core::JsonIntOr(Object, "weight", -1) == -1);
    CHECK(core::JsonIntOr(nlohmann::json{{"big", 4294967296LL}}, "big", 7) == 7);
    CHECK(core::JsonIntOr(nlohmann::json{{"big", 2147483648ULL}}, "big", 7) == 7);
    CHECK(core::JsonIntOr(nlohmann::json{{"big", 18446744073709551615ULL}}, "big", 7) == 7);
    CHECK(core::JsonIntOr(nlohmann::json{{"small", -2147483649LL}}, "small", 7) == 7);
    CHECK(core::JsonIntOr(nlohmann::json{{"edge", -2147483648LL}}, "edge", 7) == std::numeric_limits<i32>::min());
    CHECK(core::JsonBoolOr(Object, "flag", false));
    CHECK_FALSE(core::JsonBoolOr(Object, "count", false));
    CHECK(core::JsonFloatOr(nlohmann::json::array({1, 2}), "weight", 4.0f) == Approx(4.0f));

    std::vector<u32> Indices;
    core::JsonAppendIndices(Object, "indices", 6, Indices);
    CHECK(Indices == std::vector<u32>{0u, 5u, 2u});
    core::JsonAppendIndices(Object, "missing", 6, Indices);
    CHECK(Indices.size() == 3u);
}

TEST_CASE("JSON value readers check the type and range and never throw", "[core][json]") {
    const nlohmann::json Values{
        {"flag", true},
        {"float", 0.5},
        {"huge_float", 1e300},
        {"integer", -3},
        {"unsigned", 4000000000ULL},
        {"text", "hair"},
        {"array", {1, 2}},
    };
    const nlohmann::json& Flag = *core::JsonFind(Values, "flag");
    const nlohmann::json& Float = *core::JsonFind(Values, "float");
    const nlohmann::json& HugeFloat = *core::JsonFind(Values, "huge_float");
    const nlohmann::json& Integer = *core::JsonFind(Values, "integer");
    const nlohmann::json& Unsigned = *core::JsonFind(Values, "unsigned");
    const nlohmann::json& Text = *core::JsonFind(Values, "text");

    CHECK(core::JsonAsBool(Flag) == std::optional<bool>(true));
    CHECK_FALSE(core::JsonAsBool(Integer).has_value());

    CHECK(core::JsonAsF64(Float) == std::optional<f64>(0.5));
    CHECK(core::JsonAsF64(Integer) == std::optional<f64>(-3.0));
    CHECK(core::JsonAsF64(Unsigned) == std::optional<f64>(4000000000.0));
    CHECK(core::JsonAsF64(HugeFloat) == std::optional<f64>(1e300));
    CHECK_FALSE(core::JsonAsF64(Text).has_value());
    CHECK_FALSE(core::JsonAsF64(nlohmann::json(std::numeric_limits<f64>::infinity())).has_value());
    CHECK(core::JsonAsF32(Float) == std::optional<f32>(0.5f));
    CHECK_FALSE(core::JsonAsF32(HugeFloat).has_value());

    CHECK(core::JsonAsI64(Integer) == std::optional<i64>(-3));
    CHECK(core::JsonAsI32(Integer) == std::optional<i32>(-3));
    CHECK_FALSE(core::JsonAsI64(Float).has_value());
    CHECK_FALSE(core::JsonAsU64(Integer).has_value());
    CHECK_FALSE(core::JsonAsU32(Integer).has_value());
    CHECK(core::JsonAsU64(Unsigned) == std::optional<u64>(4000000000ULL));
    CHECK(core::JsonAsU32(Unsigned) == std::optional<u32>(4000000000u));
    CHECK_FALSE(core::JsonAsI32(Unsigned).has_value());
    CHECK(core::JsonAsI64(Unsigned) == std::optional<i64>(4000000000LL));
    CHECK(core::JsonAsU64(nlohmann::json(18446744073709551615ULL)) == std::optional<u64>(18446744073709551615ULL));
    CHECK_FALSE(core::JsonAsI64(nlohmann::json(18446744073709551615ULL)).has_value());

    REQUIRE(core::JsonAsString(Text) != nullptr);
    CHECK(*core::JsonAsString(Text) == "hair");
    CHECK(core::JsonAsString(Flag) == nullptr);

    CHECK(core::JsonFind(Values, "missing") == nullptr);
    CHECK(core::JsonFind(Text, "text") == nullptr);
    const nlohmann::json& Array = *core::JsonFind(Values, "array");
    REQUIRE(core::JsonElement(Array, 1) != nullptr);
    CHECK(core::JsonAsI32(*core::JsonElement(Array, 1)) == std::optional<i32>(2));
    CHECK(core::JsonElement(Array, 2) == nullptr);
    CHECK(core::JsonElement(Text, 0) == nullptr);
}

TEST_CASE("Clip key search: clamped ends, step channels, and cuts read the later key", "[core][anim][clip]") {
    const std::array<f32, 4> Times{0.0f, 1.0f, 1.0f, 3.0f};
    using Interp = asset::AnimationInterpolation;

    const anim::ClipKeySegment Before = anim::FindClipKeySegment(Times, -1.0f, Interp::Linear);
    CHECK((Before.Frame0 == 0u && Before.Frame1 == 0u && Before.Alpha == 0.0f));
    const anim::ClipKeySegment After = anim::FindClipKeySegment(Times, 5.0f, Interp::Linear);
    CHECK((After.Frame0 == 3u && After.Frame1 == 3u));
    const anim::ClipKeySegment Mid = anim::FindClipKeySegment(Times, 0.25f, Interp::Linear);
    CHECK((Mid.Frame0 == 0u && Mid.Frame1 == 1u));
    CHECK(Mid.Alpha == Approx(0.25f));
    CHECK(anim::FindClipKeySegment(Times, 0.25f, Interp::Step).Alpha == 0.0f);
    // Two keys at t = 1 (a cut): the time itself reads the later key.
    const anim::ClipKeySegment Cut = anim::FindClipKeySegment(Times, 1.0f, Interp::Linear);
    CHECK((Cut.Frame0 == 2u && Cut.Frame1 == 3u && Cut.Alpha == 0.0f));
    const std::array<f32, 1> Single{2.0f};
    CHECK(anim::FindClipKeySegment(Single, 9.0f, Interp::Linear).Frame1 == 0u);

    asset::AnimationAssetData Clip{};
    Clip.DurationSec = 2.0f;
    CHECK(anim::ResolveClipTime(Clip, 5.0f, true) == Approx(1.0f));
    CHECK(anim::ResolveClipTime(Clip, -0.5f, true) == Approx(1.5f));
    CHECK(anim::ResolveClipTime(Clip, 5.0f, false) == Approx(2.0f));
    CHECK(anim::ResolveClipTime(Clip, std::numeric_limits<f32>::quiet_NaN(), true) == 0.0f);
    Clip.DurationSec = 0.0f;
    CHECK(anim::ResolveClipTime(Clip, 5.0f, true) == 0.0f);
}

TEST_CASE("Atomic file writes replace the file and keep UTF-8 names", "[core][platform][file]") {
    const std::filesystem::path Directory = test::MakeUniqueTemporaryPath("plana_file_util");
    const std::string NameUtf8 = "\xED\x94\x84\xEB\x9D\xBC\xEB\x82\x98.txt";  // "프라나.txt"
    const std::filesystem::path Target = Directory / "sub" / platform::Utf8ToPath(NameUtf8);

    const std::string First = "first";
    REQUIRE(platform::WriteFileAtomic(Target, std::span(reinterpret_cast<const u8*>(First.data()), First.size())));
    const std::string Second = "second";
    REQUIRE(platform::WriteFileAtomic(Target, std::span(reinterpret_cast<const u8*>(Second.data()), Second.size())));

    std::ifstream In(Target, std::ios::binary);
    const std::string Read((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    In.close();
    CHECK(Read == Second);
    CHECK(platform::PathToUtf8(Target.filename()) == NameUtf8);
    std::size_t Entries = 0;
    for ([[maybe_unused]] const auto& Entry : std::filesystem::directory_iterator(Target.parent_path())) {
        ++Entries;
    }
    CHECK(Entries == 1u);  // no temporary file left behind

    std::error_code Ec;
    std::filesystem::remove_all(Directory, Ec);
}

TEST_CASE("Toon look profile and render settings share one set of shading defaults", "[core][render][toon]") {
    const runtime::ToonTuningParams Look{};
    const render::RenderToonSettings Settings = Look.ToRenderSettings(7u);
    CHECK(Settings.Shading.AmbientScale == Approx(Look.Shading.AmbientScale));
    CHECK(Settings.Shading.EyeParallaxDepth == Approx(Look.Shading.EyeParallaxDepth));
    CHECK(Settings.RampRevision == 7u);

    // A renderer used without a look profile starts from the profile's default ramp row.
    const render::RenderToonSettings Fallback{};
    CHECK(Fallback.RampRows[0].ShadowSoftness == Approx(Look.RampDefault.ShadowSoftness));
    CHECK(Fallback.RampRows[0].DeepShadowTint == Look.RampDefault.DeepShadowTint);

    // The look file keeps flat keys for the shared fields.
    runtime::ToonTuningStore Store;
    std::string Error;
    REQUIRE(
        Store.PatchFromJson(nlohmann::json{{"shading_ambient_scale", 0.5}, {"ramp_skin_shadow_threshold", 0.4}}, Error)
    );
    CHECK(Store.GetProfile("").Shading.AmbientScale == Approx(0.5f));
    CHECK(Store.GetProfile("").RampSkin.ShadowThreshold == Approx(0.4f));
    const nlohmann::json Saved = Store.ToJson();
    const nlohmann::json& Profile = Saved["profiles"]["default"];
    CHECK(Profile["shading_ambient_scale"].get<f32>() == Approx(0.5f));
    CHECK(Profile["ramp_skin_shadow_threshold"].get<f32>() == Approx(0.4f));
    CHECK(Profile.contains("ramp_hair_deep_shadow_tint"));
    CHECK_FALSE(Profile.contains("Shading"));
    CHECK_FALSE(Profile.contains("RampSkin"));
}
