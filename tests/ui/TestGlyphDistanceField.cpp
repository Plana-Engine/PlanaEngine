#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "GlyphDistanceField.h"

using namespace plana;

namespace {

constexpr u32 SpreadPixels = 8;

struct Disc {
    static constexpr u32 SizePixels = 41;
    static constexpr f32 Center = 20.3f;
    static constexpr f32 Radius = 15.0f;

    static f32 Inside(f32 X, f32 Y) {
        return Radius - std::hypot(X - Center, Y - Center);
    }

    static std::vector<u8> Coverage() {
        std::vector<u8> Pixels;
        for (u32 Y = 0; Y < SizePixels; ++Y) {
            for (u32 X = 0; X < SizePixels; ++X) {
                const f32 Covered = std::clamp(0.5f + Inside(static_cast<f32>(X), static_cast<f32>(Y)), 0.0f, 1.0f);
                Pixels.push_back(static_cast<u8>(std::lround(Covered * 255.0f)));
            }
        }
        return Pixels;
    }
};

f32 LargestErrorPixels(const ui::GlyphDistanceField& Field) {
    f32 Largest = 0.0f;
    for (u32 Y = 0; Y < Field.Height; ++Y) {
        for (u32 X = 0; X < Field.Width; ++X) {
            const f32 Spread = static_cast<f32>(SpreadPixels);
            const f32 Expected =
                std::clamp(Disc::Inside(static_cast<f32>(X) - Spread, static_cast<f32>(Y) - Spread), -Spread, Spread);
            const f32 Level = static_cast<f32>(Field.Pixels[static_cast<usize>(Y) * Field.Width + X]);
            Largest = std::max(Largest, std::abs((Level - 128.0f) / 128.0f * Spread - Expected));
        }
    }
    return Largest;
}

}  // namespace

TEST_CASE("A glyph distance field holds the distance to the edge of a disc", "[ui][text]") {
    const std::vector<u8> Pixels = Disc::Coverage();
    const ui::GlyphDistanceField Field = ui::MakeGlyphDistanceField(
        ui::GlyphCoverage{
            .Pixels = Pixels.data(),
            .RowStride = Disc::SizePixels,
            .Width = Disc::SizePixels,
            .Height = Disc::SizePixels,
        },
        SpreadPixels
    );
    REQUIRE(Field.Width == Disc::SizePixels + 2 * SpreadPixels);
    REQUIRE(Field.Height == Field.Width);
    CHECK(LargestErrorPixels(Field) < 0.3f);
}

TEST_CASE("A glyph distance field of nothing is outside everywhere", "[ui][text]") {
    const std::vector<u8> Pixels(25, u8{0});
    const ui::GlyphDistanceField Field = ui::MakeGlyphDistanceField(
        ui::GlyphCoverage{.Pixels = Pixels.data(), .RowStride = 5, .Width = 5, .Height = 5},
        SpreadPixels
    );
    CHECK(std::ranges::all_of(Field.Pixels, [](u8 Level) {
        return Level == 0;
    }));
}
