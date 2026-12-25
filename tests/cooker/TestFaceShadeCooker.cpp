#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <vector>

#include "plana/core/Types.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/FaceShadeCooker.h"

namespace {

using plana::f32;
using plana::u32;
using plana::usize;

constexpr f32 HalfWidthM = 0.08f;
constexpr f32 LowM = 1.0f;
constexpr f32 HighM = 1.2f;
constexpr plana::cooker::FaceShadeLandmarks Landmarks{
    .EyeHeightM = 1.12f,
    .NoseTipHeightM = 1.08f,
    .MouthHeightM = 1.05f,
    .ChinHeightM = 1.02f,
};

// A flat face that fills the whole UV square.
[[nodiscard]] std::vector<plana::cooker::UvVertex> MakeFace(f32 LastU = 1.0f) {
    const auto At = [LastU](f32 Right, f32 Down) {
        return plana::cooker::UvVertex{
            .PositionM = {std::lerp(-HalfWidthM, HalfWidthM, Right), std::lerp(HighM, LowM, Down), -0.1f},
            .Uv = {Right * LastU, Down},
        };
    };
    return {At(0, 0), At(1, 0), At(1, 1), At(0, 0), At(1, 1), At(0, 1)};
}

// The light angle at which a point falls into shade.
[[nodiscard]] f32 ReadLimitDegrees(const plana::cooker::DecodedImageRgba& Map, f32 X, f32 Y) {
    const auto Column = static_cast<usize>((X / HalfWidthM * 0.5f + 0.5f) * static_cast<f32>(Map.Width));
    const auto Row = static_cast<usize>((HighM - Y) / (HighM - LowM) * static_cast<f32>(Map.Height));
    const f32 Value = static_cast<f32>(Map.PixelsRgba8[(Row * Map.Width + Column) * 4u]) / 255.0f;
    return std::acos(1.0f - 2.0f * Value) * 180.0f / std::numbers::pi_v<f32>;
}

[[nodiscard]] f32 ReadShine(const plana::cooker::DecodedImageRgba& Map, f32 X, f32 Y) {
    const auto Column = static_cast<usize>((X / HalfWidthM * 0.5f + 0.5f) * static_cast<f32>(Map.Width));
    const auto Row = static_cast<usize>((HighM - Y) / (HighM - LowM) * static_cast<f32>(Map.Height));
    return 1.0f - static_cast<f32>(Map.PixelsRgba8[(Row * Map.Width + Column) * 4u + 3u]) / 255.0f;
}

}  // namespace

TEST_CASE("The drawn face shade closes over the face as the light goes round to its left", "[cooker]") {
    const plana::core::Result<plana::cooker::DecodedImageRgba> Map =
        plana::cooker::DrawFaceShade(Landmarks, MakeFace());
    REQUIRE(Map);

    const f32 FarJaw = ReadLimitDegrees(*Map, 0.06f, Landmarks.MouthHeightM);
    const f32 Middle = ReadLimitDegrees(*Map, 0.0f, Landmarks.MouthHeightM);
    const f32 NearJaw = ReadLimitDegrees(*Map, -0.06f, Landmarks.MouthHeightM);
    CHECK(FarJaw < 50.0f);
    CHECK(Middle > 85.0f);
    CHECK(Middle < 105.0f);
    CHECK(NearJaw > 145.0f);

    const f32 UnderFarEye = ReadLimitDegrees(*Map, 0.04f, 1.09f);
    const f32 BesideNose = ReadLimitDegrees(*Map, 0.012f, 1.085f);
    CHECK(UnderFarEye > 85.0f);
    CHECK(BesideNose < 75.0f);
}

TEST_CASE("The face shade marks the shine on the tip of the nose and on the lower lip", "[cooker]") {
    const plana::core::Result<plana::cooker::DecodedImageRgba> Map =
        plana::cooker::DrawFaceShade(Landmarks, MakeFace());
    REQUIRE(Map);

    CHECK(ReadShine(*Map, 0.0f, Landmarks.NoseTipHeightM + 0.003f) > 0.9f);
    CHECK(ReadShine(*Map, 0.0f, Landmarks.MouthHeightM - 0.0045f) > 0.9f);
    CHECK(ReadShine(*Map, 0.0f, Landmarks.MouthHeightM) == 0.0f);
    CHECK(ReadShine(*Map, 0.03f, Landmarks.NoseTipHeightM) == 0.0f);
}

TEST_CASE("The face shade names what is wrong with a face it cannot draw on", "[cooker]") {
    const plana::core::Result<plana::cooker::DecodedImageRgba> NotMirrored =
        plana::cooker::DrawFaceShade(Landmarks, MakeFace(0.7f));
    REQUIRE_FALSE(NotMirrored);
    CHECK(NotMirrored.error().Message == "the UVs of the face must mirror about u = 0.5");

    plana::cooker::FaceShadeLandmarks Swapped = Landmarks;
    Swapped.MouthHeightM = Landmarks.EyeHeightM;
    REQUIRE_FALSE(plana::cooker::DrawFaceShade(Swapped, MakeFace()));

    REQUIRE_FALSE(plana::cooker::DrawFaceShade(Landmarks, {}));
}
#endif
