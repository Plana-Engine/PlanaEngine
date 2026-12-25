#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/FaceShadowMap.h"
#endif

#if defined(PLANA_HAS_COOKER)
namespace {

using namespace plana;

constexpr u32 ImageWidth = 64;
constexpr u32 ImageHeight = 8;

// Lit from column LitFrom to the right edge, as a face is when the light comes from its left.
[[nodiscard]] cooker::FaceShadowImage MakeShadow(f32 LightAngleDeg, u32 LitFrom, u32 Width = ImageWidth) {
    cooker::FaceShadowImage Shadow{.LightAngleDeg = LightAngleDeg, .Name = std::to_string(LitFrom)};
    Shadow.Image.Width = Width;
    Shadow.Image.Height = ImageHeight;
    for (u32 Row = 0; Row < ImageHeight; ++Row) {
        for (u32 Column = 0; Column < Width; ++Column) {
            const u8 Value = Column >= LitFrom ? 255u : 0u;
            Shadow.Image.PixelsRgba8.insert(Shadow.Image.PixelsRgba8.end(), {Value, Value, Value, 255u});
        }
    }
    return Shadow;
}

[[nodiscard]] std::string BuildError(const std::vector<cooker::FaceShadowImage>& Images) {
    const core::Result<cooker::DecodedImageRgba> Map = cooker::BuildFaceShadowMap(Images);
    return Map ? "<accepted>" : Map.error().Message;
}

}  // namespace

TEST_CASE("A face shadow map turns dark where and when its images do", "[cooker]") {
    const std::vector<cooker::FaceShadowImage> Images = {
        MakeShadow(60.0f, 16u),
        MakeShadow(90.0f, 32u),
        MakeShadow(120.0f, 48u),
    };
    const core::Result<cooker::DecodedImageRgba> Map = cooker::BuildFaceShadowMap(Images);
    REQUIRE(Map);
    REQUIRE(Map->Width == ImageWidth);
    REQUIRE(Map->Height == ImageHeight);
    const auto Red = [&](u32 Column) {
        return i32{Map->PixelsRgba8[((usize{3u} * ImageWidth) + Column) * 4u]};
    };
    // Red is (1 - cos(angle)) / 2: 60, 90 and 120 degrees are a quarter, a half and three quarters.
    for (const auto& [Edge, Level] : {std::pair{16u, 64}, std::pair{32u, 128}, std::pair{48u, 191}}) {
        CAPTURE(Edge);
        CHECK(Red(Edge - 1u) <= Level);
        CHECK(Red(Edge) >= Level - 1);
    }
    for (u32 Column = 1; Column < ImageWidth; ++Column) {
        CAPTURE(Column);
        CHECK(Red(Column) >= Red(Column - 1u));
        CHECK(Red(Column) - Red(Column - 1u) <= 8);
    }
    CHECK(Red(0) < 8);
    CHECK(Red(ImageWidth - 1u) > 247);
}

TEST_CASE("Face shadow images that contradict each other are refused by name", "[cooker]") {
    CHECK(BuildError({MakeShadow(60.0f, 16u)}).contains("at least 2"));
    CHECK(BuildError({MakeShadow(90.0f, 16u), MakeShadow(60.0f, 32u)}).contains("'32' is at 60"));
    CHECK(BuildError({MakeShadow(60.0f, 16u), MakeShadow(180.0f, 32u)}).contains("between 0 and 180"));
    CHECK(BuildError({MakeShadow(60.0f, 16u), MakeShadow(90.0f, 20u, 32u)}).contains("as large as the first"));
    CHECK(BuildError({MakeShadow(60.0f, 32u), MakeShadow(90.0f, 16u)}).contains("'16' lights"));
    CHECK(BuildError({MakeShadow(60.0f, ImageWidth), MakeShadow(90.0f, ImageWidth)}).contains("all black"));
    // The last image may have no light left.
    CHECK(BuildError({MakeShadow(60.0f, 16u), MakeShadow(150.0f, ImageWidth)}) == "<accepted>");
}
#endif
