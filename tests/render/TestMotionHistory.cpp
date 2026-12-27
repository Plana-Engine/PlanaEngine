#include <catch2/catch_test_macros.hpp>
#include <memory>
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

// Fills this extraction's palettes with one pose.
void DrawPose(render::MotionHistoryCache& History, u64 PoseKey, const std::vector<core::Mat4>& Bones) {
    const std::shared_ptr<render::BonePaletteList> Palettes = History.TakeBonePalettes();
    static u64 LastRevision = 0;
    Palettes->Slices = {render::BonePaletteSlice{
        .PoseKey = PoseKey,
        .Revision = ++LastRevision,
        .Count = static_cast<u32>(Bones.size())
    }};
    Palettes->Matrices = Bones;
    History.RecordPoses({.From = Palettes, .To = Palettes});
}

}  // namespace

TEST_CASE("Motion history only advances on committed extractions", "[render][taa]") {
    render::MotionHistoryCache History;

    History.BeginExtraction();
    render::RenderObject First = MakeObject(1.0);
    History.TrackObject(First, 0u);
    CHECK(History.GetPreviousPoses().To == nullptr);
    DrawPose(History, 42u, std::vector<core::Mat4>(2u, core::Mat4{2.0f}));
    History.RecordMorphWeights(42u, {render::MotionMorphWeight{.MorphTargetName = "blink", .Weight = 0.25f}});
    History.Commit();
    CHECK_FALSE(First.HasPreviousTransform);

    History.BeginExtraction();
    render::RenderObject Capture = MakeObject(5.0);
    History.TrackObject(Capture, 0u);
    REQUIRE(Capture.HasPreviousTransform);
    CHECK(Capture.PreviousWorldPosition.ToDVec3().x == 1.0);
    DrawPose(History, 42u, std::vector<core::Mat4>(2u, core::Mat4{9.0f}));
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

    REQUIRE(History.GetPreviousPoses().To != nullptr);
    const render::BonePaletteSlice* const PreviousPose = History.GetPreviousPoses().To->Find(42u);
    REQUIRE(PreviousPose != nullptr);
    CHECK(PreviousPose->Count == 2u);
    CHECK(History.GetPreviousPoses().To->Matrices[0][0][0] == 2.0f);
    CHECK(History.GetPreviousPoses().To->Find(43u) == nullptr);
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
    CHECK(History.GetPreviousPoses().To == nullptr);
}

TEST_CASE("Bone palettes are filled again only when no scene holds them", "[render][taa]") {
    render::MotionHistoryCache History;
    const auto ExtractPose = [&History](f32 Value) {
        History.BeginExtraction();
        DrawPose(History, 42u, {core::Mat4{Value}});
        History.Commit();
        return History.GetPreviousPoses().To;
    };
    const std::shared_ptr<const render::BonePaletteList> HeldByScene = ExtractPose(1.0f);
    const render::BonePaletteList* const Second = ExtractPose(2.0f).get();
    CHECK(ExtractPose(3.0f).get() != Second);
    CHECK(ExtractPose(4.0f).get() == Second);
    CHECK(HeldByScene->Matrices[0][0][0] == 1.0f);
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
