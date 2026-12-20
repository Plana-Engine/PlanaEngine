#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "plana/render/MotionHistory.h"

using namespace plana;

namespace {

[[nodiscard]] render::RenderObject MakeObject(f64 X) {
    render::RenderObject Object{};
    Object.EntityId = 7u;
    Object.WorldPosition = core::WorldPosition64{X, 0.0, 0.0};
    return Object;
}

}  // namespace

TEST_CASE("Motion history only advances on committed extractions", "[render][taa]") {
    render::MotionHistoryCache History;

    History.BeginExtraction();
    render::RenderObject First = MakeObject(1.0);
    History.TrackObject(First, 0u);
    std::vector<core::Mat4> PreviousPalette;
    const std::vector<core::Mat4> Palette1(2u, core::Mat4{1.0f});
    History.TrackBonePalette(42u, Palette1, PreviousPalette);
    History.RecordMorphWeights(42u, {render::MotionMorphWeight{.MorphTargetName = "blink", .Weight = 0.25f}});
    History.Commit();
    CHECK_FALSE(First.HasPreviousTransform);
    CHECK(PreviousPalette.size() == 2u);

    History.BeginExtraction();
    render::RenderObject Capture = MakeObject(5.0);
    History.TrackObject(Capture, 0u);
    REQUIRE(Capture.HasPreviousTransform);
    CHECK(Capture.PreviousWorldPosition.ToDVec3().x == 1.0);
    History.RecordMorphWeights(42u, {render::MotionMorphWeight{.MorphTargetName = "blink", .Weight = 0.9f}});

    History.BeginExtraction();
    render::RenderObject Second = MakeObject(2.0);
    History.TrackObject(Second, 0u);
    REQUIRE(Second.HasPreviousTransform);
    CHECK(Second.PreviousWorldPosition.ToDVec3().x == 1.0);
    const std::vector<render::MotionMorphWeight>* PreviousMorphs = History.FindPreviousMorphWeights(42u);
    REQUIRE(PreviousMorphs != nullptr);
    REQUIRE(PreviousMorphs->size() == 1u);
    CHECK((*PreviousMorphs)[0].Weight == 0.25f);

    PreviousPalette.clear();
    const std::vector<core::Mat4> Palette3(3u, core::Mat4{2.0f});
    History.TrackBonePalette(42u, Palette3, PreviousPalette);
    REQUIRE(PreviousPalette.size() == 3u);
    CHECK(PreviousPalette[0][0][0] == 2.0f);
    History.Commit();

    History.BeginExtraction();
    render::RenderObject Third = MakeObject(3.0);
    History.TrackObject(Third, 0u);
    CHECK(Third.PreviousWorldPosition.ToDVec3().x == 2.0);

    History.Clear();
    History.BeginExtraction();
    render::RenderObject AfterClear = MakeObject(4.0);
    History.TrackObject(AfterClear, 0u);
    CHECK_FALSE(AfterClear.HasPreviousTransform);
    CHECK(History.FindPreviousMorphWeights(42u) == nullptr);
}

TEST_CASE("A read-only extraction keeps the last committed visible objects", "[render][taa]") {
    render::MotionHistoryCache History;
    History.BeginExtraction();
    auto First = MakeObject(1.0);
    History.TrackObject(First, 0u);
    History.Commit();
    CHECK(History.PreviousObjectCount() == 1u);
    History.BeginExtraction(false);
    auto Preview = MakeObject(2.0);
    History.TrackObject(Preview, 0u);
    REQUIRE(Preview.HasPreviousTransform);
    CHECK(Preview.PreviousWorldPosition.X == 1.0);
    History.Commit();
    History.BeginExtraction();
    auto Next = MakeObject(3.0);
    History.TrackObject(Next, 0u);
    CHECK(Next.PreviousWorldPosition.X == 1.0);
    History.Commit();
    History.BeginExtraction();
    History.Commit();
    CHECK(History.PreviousObjectCount() == 0u);
    History.BeginExtraction();
    auto Back = MakeObject(4.0);
    History.TrackObject(Back, 0u);
    CHECK_FALSE(Back.HasPreviousTransform);
}
