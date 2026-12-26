#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <span>
#include <vector>

#include "GroundCoverPlacement.h"

using namespace plana;

namespace {

// How many of the copies stand in each cell of a grid over the square patch.
[[nodiscard]] std::vector<u32> CountPerCell(
    std::span<const render_extract::GroundCoverCopy> Copies,
    const render_extract::GroundCoverPatch& Patch,
    f32 EdgeM,
    u32 CellsPerEdge
) {
    std::vector<u32> Counts(static_cast<usize>(CellsPerEdge) * CellsPerEdge, 0u);
    for (const render_extract::GroundCoverCopy& Copy : Copies) {
        const core::Vec2 InPatch =
            core::Vec2{Copy.Position.x - Patch.Center.x, Copy.Position.z - Patch.Center.z} / EdgeM + 0.5f;
        const core::UVec2 Cell =
            glm::min(core::UVec2{InPatch * static_cast<f32>(CellsPerEdge)}, core::UVec2{CellsPerEdge - 1u});
        ++Counts[static_cast<usize>(Cell.y) * CellsPerEdge + Cell.x];
    }
    return Counts;
}

}  // namespace

TEST_CASE("Ground cover fills its area at the wanted spacing", "[landscape]") {
    const landscape::GroundCoverComponent Cover{.SizeM = {30.0f, 12.0f}, .SpacingM = 0.5f};
    const render_extract::GroundCoverPlacement Placement = render_extract::PlaceGroundCover(Cover);

    CHECK(static_cast<f32>(Placement.Copies.size()) == Catch::Approx(30.0f * 12.0f * 4.0f).epsilon(0.01));
    CHECK(std::ranges::all_of(Placement.Copies, [&](const render_extract::GroundCoverCopy& Copy) {
        return std::abs(Copy.Position.x) <= 15.0f && std::abs(Copy.Position.z) <= 6.0f && Copy.Position.y == 0.0f &&
            Copy.Scale >= Cover.MinScale && Copy.Scale <= Cover.MaxScale;
    }));
    CHECK(Placement.Patches.size() < 20u);
}

TEST_CASE("Ground cover gives the same places for the same seed only", "[landscape]") {
    const auto PlaceOfFirst = [](u32 Seed) {
        return render_extract::PlaceGroundCover({.SizeM = {8.0f, 8.0f}, .Seed = Seed}).Copies.front().Position;
    };
    CHECK(PlaceOfFirst(1u) == PlaceOfFirst(1u));
    CHECK(PlaceOfFirst(1u) != PlaceOfFirst(2u));
}

TEST_CASE("A part of a patch still covers all of it evenly", "[landscape]") {
    const landscape::GroundCoverComponent Cover{
        .SizeM = {8.0f, 8.0f},
        .SpacingM = 0.36f,
        .FullDensityDistanceM = 10.0f,
        .ViewDistanceM = 40.0f,
    };
    const render_extract::GroundCoverPlacement Placement = render_extract::PlaceGroundCover(Cover);
    REQUIRE(Placement.Patches.size() == 1u);
    const render_extract::GroundCoverPatch& Patch = Placement.Patches.front();
    const std::span Copies(Placement.Copies);

    for (const u32 Share : {1u, 4u, 8u}) {
        const u32 Taken = Patch.Count / Share;
        const auto Counts = CountPerCell(Copies.first(Taken), Patch, 8.0f, 4u);
        const f32 Even = static_cast<f32>(Taken) / 16.0f;
        INFO("1/" << Share << " of the copies");
        CHECK(static_cast<f32>(std::ranges::min(Counts)) >= 0.4f * Even);
        CHECK(static_cast<f32>(std::ranges::max(Counts)) <= 1.6f * Even);
    }
    CHECK(std::ranges::is_sorted(Copies, std::ranges::greater{}, &render_extract::GroundCoverCopy::VisibleDistanceM));
    CHECK(Copies.front().VisibleDistanceM == Catch::Approx(40.0f).margin(0.1));
    CHECK(Copies.back().VisibleDistanceM == Catch::Approx(10.0f).margin(0.1));
}

TEST_CASE("Ground cover never makes more copies than its limit", "[landscape]") {
    const render_extract::GroundCoverPlacement Placement =
        render_extract::PlaceGroundCover({.SizeM = {500.0f, 500.0f}, .SpacingM = 0.1f});
    CHECK(
        static_cast<f32>(Placement.Copies.size()) == Catch::Approx(render_extract::MaxGroundCoverCopies).epsilon(0.01)
    );
}
