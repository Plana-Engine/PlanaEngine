#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "plana/render/MotionHistory.h"

using namespace plana;

namespace {

[[nodiscard]] render::RenderObject MakeObject(f64 X) {
    render::RenderObject Obj{};
    Obj.EntityId = 7u;
    Obj.WorldPosition = core::WorldPos64{X, 0.0, 0.0};
    return Obj;
}

}  // namespace

TEST_CASE("Motion history only advances on committed extractions", "[render][taa][m7]") {
    render::MotionHistoryCache History;

    // Frame 1 (presented): no history yet.
    History.BeginExtraction();
    render::RenderObject First = MakeObject(1.0);
    History.TrackObject(First, 0u);
    std::vector<core::Mat4> PrevPalette;
    const std::vector<core::Mat4> Palette1(2u, core::Mat4{1.0f});
    History.TrackBonePalette(42u, Palette1, PrevPalette);
    History.RecordMorphWeights(42u, {render::MotionMorphWeight{.MorphTargetName = "blink", .Weight = 0.25f}});
    History.Commit();
    CHECK_FALSE(First.HasPrevTransform);
    CHECK(PrevPalette.size() == 2u);

    // An offscreen capture between frames reads the history but must not replace it.
    History.BeginExtraction();
    render::RenderObject Capture = MakeObject(5.0);
    History.TrackObject(Capture, 0u);
    REQUIRE(Capture.HasPrevTransform);
    CHECK(Capture.PrevWorldPosition.ToDVec3().x == 1.0);
    History.RecordMorphWeights(42u, {render::MotionMorphWeight{.MorphTargetName = "blink", .Weight = 0.9f}});

    // Frame 2 (presented) still sees frame 1 as its previous frame.
    History.BeginExtraction();
    render::RenderObject Second = MakeObject(2.0);
    History.TrackObject(Second, 0u);
    REQUIRE(Second.HasPrevTransform);
    CHECK(Second.PrevWorldPosition.ToDVec3().x == 1.0);
    const std::vector<render::MotionMorphWeight>* PrevMorphs = History.FindPrevMorphWeights(42u);
    REQUIRE(PrevMorphs != nullptr);
    REQUIRE(PrevMorphs->size() == 1u);
    CHECK((*PrevMorphs)[0].Weight == 0.25f);

    // A palette whose joint count changed falls back to the current palette.
    PrevPalette.clear();
    const std::vector<core::Mat4> Palette3(3u, core::Mat4{2.0f});
    History.TrackBonePalette(42u, Palette3, PrevPalette);
    REQUIRE(PrevPalette.size() == 3u);
    CHECK(PrevPalette[0][0][0] == 2.0f);
    History.Commit();

    History.BeginExtraction();
    render::RenderObject Third = MakeObject(3.0);
    History.TrackObject(Third, 0u);
    CHECK(Third.PrevWorldPosition.ToDVec3().x == 2.0);

    History.Clear();
    History.BeginExtraction();
    render::RenderObject AfterClear = MakeObject(4.0);
    History.TrackObject(AfterClear, 0u);
    CHECK_FALSE(AfterClear.HasPrevTransform);
    CHECK(History.FindPrevMorphWeights(42u) == nullptr);
}
