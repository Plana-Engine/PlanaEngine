// Locomotion debug draw (character.locomotion_debug_draw, world::DebugDrawParams::Locomotion): the lines a person tunes
// locomotion by.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "LocomotionDebugDraw.h"
#include "MotionVariant.h"
#include "ThirdPersonSampleSession.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana {
namespace {

using test::ThirdPersonSampleSession;

// The lines of one color on the ground plane, as [x, z] from start to end.
struct FlatLine {
    core::Vec2 StartM{0.0f, 0.0f};
    core::Vec2 EndM{0.0f, 0.0f};
};

std::vector<FlatLine> LinesOfColor(const world::DebugDrawBuffer& Debug, const core::Vec4& Color) {
    std::vector<FlatLine> Lines;
    for (const world::DebugLineCommand& Line : Debug.GetLines()) {
        if (glm::length(Line.Color - Color) < 1e-4f) {
            Lines.push_back(
                FlatLine{
                    .StartM = core::Vec2{static_cast<f32>(Line.Start.X), static_cast<f32>(Line.Start.Z)},
                    .EndM = core::Vec2{static_cast<f32>(Line.End.X), static_cast<f32>(Line.End.Z)},
                }
            );
        }
    }
    return Lines;
}

std::vector<FlatLine> DrawLocomotion(ThirdPersonSampleSession& Session) {
    world::World& World = Session.Engine.GetWorld();
    World.GetDebugDraw().Clear();
    REQUIRE(Session.Engine.PatchTuning("debug_draw", core::Json{{"locomotion", true}}));
    character::LocomotionDebugDrawWorld View(World);
    character::EmitLocomotionDebugDraw(View);
    return LinesOfColor(World.GetDebugDraw(), core::Vec4{0.25f, 0.55f, 1.0f, 1.0f});
}

}  // namespace

TEST_CASE(
    "Third Person Sample: locomotion debug draw shows the move input and both motion matching paths ahead",
    "[game_project][third_person_sample][anim][slow]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    std::string Error;
    const std::optional<test::MotionVariant> Variant = test::ReadMotionVariantFile(
        std::filesystem::path{PLANA_TEST_MOTION_VARIANT_DIR} /
            (std::string{"motion_matching_o3de_follow"} + std::string{test::MotionVariantFileSuffix}),
        Error
    );
    INFO(Error);
    REQUIRE(Variant.has_value());
    REQUIRE(test::ApplyMotionVariant(Session.Engine, Session.Player, Variant.value_or(test::MotionVariant{}), Error));

    Session.Step(30);
    CHECK(DrawLocomotion(Session).empty());

    Session.StepWithStick(60, core::Vec2{0.0f, 1.0f}, false);
    const std::vector<FlatLine> Input = DrawLocomotion(Session);
    // Shaft and the two strokes of the head.
    REQUIRE(Input.size() == 3u);
    const core::Vec2 InputDirection = glm::normalize(Input[0].EndM - Input[0].StartM);
    CHECK(glm::length(Input[0].EndM - Input[0].StartM) > 0.9f);

    const world::DebugDrawBuffer& Debug = Session.Engine.GetWorld().GetDebugDraw();
    const std::vector<FlatLine> Predicted = LinesOfColor(Debug, core::Vec4{0.25f, 0.95f, 0.35f, 1.0f});
    const std::vector<FlatLine> Playing = LinesOfColor(Debug, core::Vec4{1.0f, 0.6f, 0.15f, 1.0f});
    REQUIRE(Predicted.size() == 3u);
    REQUIRE(Playing.size() == 3u);
    // Both paths lead about a walk's second ahead, the way the stick points.
    for (const std::vector<FlatLine>* Path : {&Predicted, &Playing}) {
        const core::Vec2 Travel = Path->back().EndM - Path->front().StartM;
        INFO("path travel " << glm::length(Travel) << " m");
        CHECK(glm::length(Travel) > 0.5f);
        CHECK(glm::dot(glm::normalize(Travel), InputDirection) > 0.8f);
    }
}

}  // namespace plana
