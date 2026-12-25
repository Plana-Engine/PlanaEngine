#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/HairShadeCooker.h"

namespace {

using namespace plana;

// An upright tube of hair unrolled over the whole map, with the crown on top.
[[nodiscard]] std::vector<cooker::UvVertex> MakeHair() {
    constexpr u32 Sides = 64;
    constexpr f32 RadiusM = 0.1f;
    constexpr f32 LengthM = 0.4f;
    const auto Corner = [](u32 Side, f32 Down) {
        const f32 U = static_cast<f32>(Side) / static_cast<f32>(Sides);
        const f32 Angle = U * 2.0f * std::numbers::pi_v<f32>;
        return cooker::UvVertex{
            .PositionM = {std::cos(Angle) * RadiusM, 1.5f - Down * LengthM, std::sin(Angle) * RadiusM},
            .Uv = {U, Down},
        };
    };
    std::vector<cooker::UvVertex> Triangles;
    for (u32 Side = 0; Side < Sides; ++Side) {
        const cooker::UvVertex Top = Corner(Side, 0.0f);
        const cooker::UvVertex Bottom = Corner(Side + 1u, 1.0f);
        Triangles.insert(Triangles.end(), {Top, Corner(Side + 1u, 0.0f), Bottom, Top, Bottom, Corner(Side, 1.0f)});
    }
    return Triangles;
}

[[nodiscard]] i32 ReadBias(const cooker::DecodedImageRgba& Map, u32 X, u32 Y) {
    return Map.PixelsRgba8[(usize{Y} * Map.Width + X) * 4u + 1u];
}

}  // namespace

TEST_CASE("The drawn hair shade runs down the hair in locks that meet at the crown", "[cooker]") {
    constexpr u32 LockCount = 8;
    const core::Result<cooker::DecodedImageRgba> Map = cooker::DrawHairShade(LockCount, MakeHair());
    REQUIRE(Map);

    const u32 Middle = Map->Height / 2u;
    i32 Lowest = 255;
    i32 Highest = 0;
    u32 Rises = 0;
    bool Above = false;
    for (u32 X = 0; X < Map->Width; ++X) {
        const i32 Bias = ReadBias(*Map, X, Middle);
        CHECK(std::abs(Bias - ReadBias(*Map, X, Map->Height - 9u)) <= 2);
        CHECK(std::abs(ReadBias(*Map, X, 1u) - 128) <= 2);
        Lowest = std::min(Lowest, Bias);
        Highest = std::max(Highest, Bias);
        Rises += !Above && Bias > 140 ? 1u : 0u;
        Above = Bias > 140 || (Above && Bias > 116);
    }
    CHECK(Lowest < 110);
    CHECK(Highest > 150);
    CHECK(Rises >= LockCount / 2u);
    CHECK(Rises <= LockCount * 3u);

    REQUIRE_FALSE(cooker::DrawHairShade(LockCount, {}));
}
#endif
