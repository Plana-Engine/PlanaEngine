// Helpers that replaced copy-pasted code (one owner each): ASCII case folding, quaternion math,
// clip key search, atomic file writes, and the toon shading values shared by the look profile and the render settings.

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/anim/ClipChannels.h"
#include "plana/core/AsciiText.h"
#include "plana/core/ClosestName.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/SrgbTransfer.h"
#include "plana/core/UnknownName.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/RenderScene.h"
#include "plana/render_extract/RenderLookTuning.h"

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

TEST_CASE("TrimAscii drops the spaces, tabs and line ends around a text", "[core]") {
    CHECK(core::TrimAscii(" \t a b \r\n") == "a b");
    CHECK(core::TrimAscii("a") == "a");
    CHECK(core::TrimAscii(" \r\n").empty());
    CHECK(core::TrimAscii("").empty());
}

TEST_CASE("Every sRGB byte comes back from linear light", "[core]") {
    for (u32 Value = 0; Value <= 255u; ++Value) {
        CHECK(core::LinearToSrgbByte(core::SrgbByteToLinear(static_cast<u8>(Value))) == Value);
    }
    CHECK(core::SrgbToLinear(0.5f) == Approx(0.214041f));
    CHECK(core::LinearToSrgbByte(-1.0f) == 0u);
    CHECK(core::LinearToSrgbByte(2.0f) == 255u);
    CHECK(core::LinearToSrgbByte(std::numeric_limits<f32>::quiet_NaN()) == 0u);
    // As rounding the curve itself, also right beside the values where the byte changes.
    u32 Different = 0;
    for (u32 Step = 0; Step <= 200'000u; ++Step) {
        const f32 Linear = static_cast<f32>(Step) / 200'000.0f;
        Different += core::LinearToSrgbByte(Linear) != std::lround(core::LinearToSrgb(Linear) * 255.0f) ? 1u : 0u;
    }
    CHECK(Different == 0u);
}

TEST_CASE("The shortest arc turns one direction onto another, opposite ones by half a turn", "[core][math]") {
    const auto ExpectTurnsOnto = [](const core::Vec3& From, const core::Vec3& To, f32 AngleDeg) {
        const core::Quat Turn = core::ShortestArcRotation(From, To);
        INFO("from " << From.x << ' ' << From.y << ' ' << From.z << " to " << To.x << ' ' << To.y << ' ' << To.z);
        CHECK(glm::length(Turn) == Approx(1.0f));
        CHECK(glm::distance(Turn * From, To) == Approx(0.0f).margin(1e-5));
        CHECK(glm::degrees(glm::angle(Turn)) == Approx(AngleDeg).margin(1e-2));
    };
    ExpectTurnsOnto(core::Axis::Up, core::Axis::Up, 0.0f);
    ExpectTurnsOnto(core::Axis::Up, core::Axis::Right, 90.0f);
    ExpectTurnsOnto(core::Axis::Forward, glm::normalize(core::Vec3{1.0f, 1.0f, -1.0f}), 54.7356f);
    ExpectTurnsOnto(core::Axis::Up, -core::Axis::Up, 180.0f);
    // Right crossed with itself is zero, so its half turn takes the second axis.
    ExpectTurnsOnto(core::Axis::Right, -core::Axis::Right, 180.0f);
    ExpectTurnsOnto(core::Axis::Forward, -core::Axis::Forward, 180.0f);

    // The half turn's axis is at right angles to the direction it turns.
    const core::Quat HalfTurn = core::ShortestArcRotation(core::Axis::Right, -core::Axis::Right);
    CHECK(glm::dot(glm::axis(HalfTurn), core::Axis::Right) == Approx(0.0f).margin(1e-6));
    CHECK(std::abs(glm::dot(glm::axis(HalfTurn), core::Axis::Forward)) == Approx(1.0f));
    const core::Quat UpHalfTurn = core::ShortestArcRotation(core::Axis::Up, -core::Axis::Up);
    CHECK(std::abs(glm::dot(glm::axis(UpHalfTurn), core::Axis::Forward)) == Approx(1.0f));
}

TEST_CASE("Shared quaternion helpers take the short arc, clamp, and survive bad input", "[core][math]") {
    const core::Quat Identity{1.0f, 0.0f, 0.0f, 0.0f};
    const core::Quat Turn = glm::angleAxis(glm::radians(90.0f), core::Vec3{0.0f, 1.0f, 0.0f});

    const core::Quat Half = core::SlerpShortest(Identity, -Turn, 0.5f);
    CHECK(std::abs(glm::dot(Half, glm::angleAxis(glm::radians(45.0f), core::Vec3{0.0f, 1.0f, 0.0f}))) == Approx(1.0f));
    CHECK(std::abs(glm::dot(core::SlerpShortest(Identity, Turn, 2.0f), Turn)) == Approx(1.0f));
    CHECK(std::abs(glm::dot(core::SlerpShortest(Identity, Turn, -1.0f), Identity)) == Approx(1.0f));

    const f32 Nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(core::SafeNormalizeQuat(core::Quat{Nan, 0.0f, 0.0f, 0.0f}) == Identity);
    CHECK(core::SafeNormalizeQuat(core::Quat{0.0f, 0.0f, 0.0f, 0.0f}) == Identity);
    CHECK(core::NormalizeOrIdentity(core::Quat{0.0f, 0.0f, 0.0f, 0.0f}) == Identity);
    CHECK(std::isnan(core::NormalizeOrIdentity(core::Quat{Nan, 0.0f, 0.0f, 0.0f}).w));
    CHECK(glm::length(core::SafeNormalizeQuat(core::Quat{2.0f, 0.0f, 0.0f, 0.0f})) == Approx(1.0f));

    core::Mat4 Matrix = glm::mat4_cast(Turn) * glm::scale(core::Mat4{1.0f}, core::Vec3{-2.0f, 3.0f, 0.5f});
    Matrix[3] = core::Vec4{5.0f, 6.0f, 7.0f, 1.0f};
    const core::Quat Extracted = core::ExtractRotation(Matrix);
    CHECK(glm::length(Extracted) == Approx(1.0f));
    CHECK(glm::determinant(glm::mat3_cast(Extracted)) == Approx(1.0f));
    CHECK(core::ExtractRotation(glm::scale(core::Mat4{1.0f}, core::Vec3{0.0f, 1.0f, 1.0f})) == Identity);
    CHECK(std::abs(glm::dot(core::ExtractRotation(glm::mat4_cast(Turn)), Turn)) == Approx(1.0f));
}

TEST_CASE("A composed transform is exactly the product of its translation, rotation and scale", "[core][math]") {
    for (i32 Step = 0; Step < 200; ++Step) {
        const f32 Angle = static_cast<f32>(Step) * 0.37f;
        const core::Vec3 Translation{std::sin(Angle) * 120.0f, Angle, -3.0f * Angle};
        const core::Quat Rotation = glm::angleAxis(Angle, glm::normalize(core::Vec3{std::cos(Angle), 0.3f, 0.7f}));
        const core::Vec3 Scale{0.5f + Angle, -1.0f, static_cast<f32>(Step % 3)};
        const core::Mat4 Product = glm::translate(core::Mat4{1.0f}, Translation) * glm::mat4_cast(Rotation) *
            glm::scale(core::Mat4{1.0f}, Scale);
        REQUIRE(core::ComposeTransform(Translation, Rotation, Scale) == Product);
    }
}

TEST_CASE("Smoothing covers the same way in one long step as in two short ones", "[core][math]") {
    const f32 HalfStep = core::SmoothingBlend(4.0f, 0.1f);
    const f32 WholeStep = core::SmoothingBlend(4.0f, 0.2f);
    CHECK(glm::mix(glm::mix(0.0f, 1.0f, HalfStep), 1.0f, HalfStep) == Approx(WholeStep));
    CHECK(WholeStep == Approx(0.550671f));
    CHECK(core::SmoothingBlend(4.0f, 0.0f) == 0.0f);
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
    const anim::ClipKeySegment Cut = anim::FindClipKeySegment(Times, 1.0f, Interp::Linear);
    CHECK((Cut.Frame0 == 2u && Cut.Frame1 == 3u && Cut.Alpha == 0.0f));
    const std::array<f32, 1> Single{2.0f};
    CHECK(anim::FindClipKeySegment(Single, 9.0f, Interp::Linear).Frame1 == 0u);

    asset::AnimationAssetData Clip{};
    Clip.DurationSec = 2.0f;
    CHECK(anim::ResolveClipTime(Clip, 5.0f, true) == Approx(1.0f));
    CHECK(anim::ResolveClipTime(Clip, -0.5f, true) == Approx(1.5f));
    CHECK(anim::ResolveClipTime(Clip, 5.0f, false) == Approx(2.0f));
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

TEST_CASE("Toon look component and render settings share one set of shading defaults", "[core][render][toon]") {
    const render_extract::ToonComponent Look{};
    const render::RenderToonSettings Settings = Look.ToRenderSettings();
    CHECK(Settings.Shading.AmbientScale == Approx(Look.Shading.AmbientScale));
    CHECK(Settings.Shading.EyeParallaxDepthUv == Approx(Look.Shading.EyeParallaxDepthUv));

    const render::RenderToonSettings Fallback{};
    CHECK(Fallback.RampRows[0].ShadowSoftnessRatio == Approx(Look.RampDefault.ShadowSoftnessRatio));
    CHECK(Fallback.RampRows[0].DeepShadowTint == Look.RampDefault.DeepShadowTint);

    const core::TypeDescriptor& Descriptor = render_extract::ToonComponent::DescribeType();
    render_extract::ToonComponent Edited{};
    REQUIRE(Descriptor.PatchFromJson(
        &Edited,
        core::Json{{"shading_ambient_scale", 0.5}, {"ramp_skin_shadow_threshold_ratio", 0.4}},
        core::FieldFilter::All
    ));
    CHECK(Edited.Shading.AmbientScale == Approx(0.5f));
    CHECK(Edited.RampSkin.ShadowThresholdRatio == Approx(0.4f));
    const core::Json Saved = Descriptor.ToJson(&Edited, core::FieldFilter::Saved);
    CHECK(test::ValueOf(Saved["shading_ambient_scale"].AsF32()) == Approx(0.5f));
    CHECK(test::ValueOf(Saved["ramp_skin_shadow_threshold_ratio"].AsF32()) == Approx(0.4f));
    CHECK(Saved.Contains("ramp_hair_deep_shadow_tint"));
    CHECK_FALSE(Saved.Contains("Shading"));
    CHECK_FALSE(Saved.Contains("RampSkin"));
}

TEST_CASE("An unknown name shows the known ones, and from a long list the closest", "[core]") {
    using plana::core::DescribeUnknownName;
    constexpr std::array<std::string_view, 2> Few = {"clip", "weight"};
    CHECK(DescribeUnknownName("key", "wieght", Few) == "unknown key 'wieght' (known: clip, weight)");

    constexpr std::array<std::string_view, 13> Many = {
        "alpha",
        "bravo",
        "charlie",
        "delta",
        "echo",
        "foxtrot",
        "golf",
        "hotel",
        "india",
        "juliet",
        "kilo",
        "lima",
        "mike"
    };
    CHECK(DescribeUnknownName("key", "foxtrott", Many).ends_with("; did you mean 'foxtrot'?"));
    CHECK_FALSE(DescribeUnknownName("key", "zzzzzzzz", Many).contains("did you mean"));

    using plana::core::FindClosestName;
    constexpr std::array<std::string_view, 5> Keys = {"ArrowUp", "KeyA", "KeyE", "KeyW", "LeftShift"};
    CHECK(FindClosestName("W", Keys) == "KeyW");
    CHECK(FindClosestName("E", Keys) == "KeyE");
    CHECK(FindClosestName("Shift", Keys) == "LeftShift");
    CHECK(FindClosestName("keya", Keys) == "KeyA");
    CHECK(FindClosestName("zzzz", Keys).empty());
    CHECK(FindClosestName("", Keys).empty());
}
