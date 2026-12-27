#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "TestGpu.h"
#include "ThirdPersonMovementStations.h"
#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using test::ThirdPersonSampleSession;

constexpr std::array<f64, 3> LedgeHeightsM = {0.3, 0.45, 0.6};
constexpr f64 LedgeFirstXM = -23.0;
constexpr f64 LedgeSpacingM = 2.0;
constexpr f64 LedgeStartZM = -6.0;
constexpr f64 WalkableLedgeM = 0.5;

constexpr std::array<f64, 3> DropHeightsM = {1.0, 2.0, 3.0};
constexpr f64 DropFirstXM = -31.0;
constexpr f64 DropSpacingM = 3.0;
constexpr f64 DropPlatformStartZM = -8.0;

constexpr f64 SteepSlopeAngleDeg = 50.0;
constexpr f64 SteepSlopeXM = -25.0;
constexpr f64 SteepSlopeHeightM = 2.0;
constexpr f64 SteepSlopeStartZM = -12.0;

[[nodiscard]] f64 LedgeXM(usize Index) {
    return LedgeFirstXM - LedgeSpacingM * static_cast<f64>(Index);
}

[[nodiscard]] f64 DropXM(usize Index) {
    return DropFirstXM - DropSpacingM * static_cast<f64>(Index);
}

[[nodiscard]] f64 SteepSlopeSurfaceM(f64 Z) {
    return std::clamp((SteepSlopeStartZM - Z) * std::tan(glm::radians(SteepSlopeAngleDeg)), 0.0, SteepSlopeHeightM);
}

[[nodiscard]] i32 StepUntilGrounded(ThirdPersonSampleSession& Session, i32 MaxFrames, bool Forward) {
    for (i32 Frame = 1; Frame <= MaxFrames; ++Frame) {
        Session.Step(1, Forward);
        if (Session.PlayerCharacter().IsGrounded) {
            return Frame;
        }
    }
    return -1;
}

void CheckAnkleOnGround(
    const ThirdPersonSampleSession& Session,
    asset::HumanoidBoneId Foot,
    asset::HumanoidBoneId Toes
) {
    const std::optional<core::WorldPosition64> Ankle = Session.BoneWorldPosition(Foot);
    const std::optional<core::WorldPosition64> ToesPosition = Session.BoneWorldPosition(Toes);
    if (!Ankle.has_value()) {
        FAIL("the avatar maps no foot bone");
        return;
    }
    std::optional<f64> GroundY = Session.GroundHeightBelow(*Ankle);
    if (ToesPosition.has_value()) {
        if (const std::optional<f64> ToesGroundY = Session.GroundHeightBelow(*ToesPosition); ToesGroundY.has_value()) {
            GroundY = std::max(GroundY.value_or(*ToesGroundY), *ToesGroundY);
        }
    }
    if (!GroundY.has_value()) {
        FAIL("no ground under the foot");
        return;
    }
    const std::optional<f64> AnkleHeightM = Ankle->Y - *GroundY;
    INFO("ankle height above the ground under it " << *AnkleHeightM << " m");
    CHECK(*AnkleHeightM > -0.04);
    CHECK(*AnkleHeightM < 0.2);
}

}  // namespace

TEST_CASE(
    "Third Person Sample: movement station frames for review",
    "[third_person_sample][game_project][render][gpu]"
) {
    if (!test::IsReviewRequested()) {
        SKIP("Review frames are rendered only when PLANA_REVIEW_FRAMES asks for them");
    }
    ThirdPersonSampleSession Session(true);
    if (!Session.Initialized) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping movement station capture");
        return;
    }
    test::SpawnMovementStations(Session.Engine.GetWorld());
    REQUIRE(Session.Engine.PatchTuning("render", core::Json{{"AutoExposureEnabled", false}}));
    Session.Step(10);
    const auto Capture = [&Session](const char* Name) {
        render::ImageRgba8 Image;
        REQUIRE(Session.Engine.RenderAndCaptureOffscreen(Image, true));
        CHECK_FALSE(Image.Pixels.empty());
        test::SaveTestImage(std::format("third_person_stations_{}", Name), Image);
    };

    Session.PlacePlayer(core::WorldPosition64{LedgeXM(1), LedgeHeightsM[1] + 0.05, LedgeStartZM - 1.0}, 0.0f);
    Session.SetCamera(30.0f, 18.0f);
    Session.Step(45);
    Capture("ledges");

    Session.PlacePlayer(core::WorldPosition64{LedgeXM(1), LedgeHeightsM[1] + 0.05, LedgeStartZM + 0.2}, 0.0f);
    Session.SetCamera(-90.0f, 8.0f);
    Session.Step(60);
    Capture("ledge_edge");

    Session.PlacePlayer(core::WorldPosition64{DropXM(2), DropHeightsM[2] + 0.05, DropPlatformStartZM - 0.8}, 0.0f);
    Session.SetCamera(-90.0f, 8.0f);
    Session.Step(30);
    for (i32 Frame = 0; Frame < 120 && Session.PlayerCharacter().IsGrounded; ++Frame) {
        Session.Step(1, true);
    }
    CHECK(StepUntilGrounded(Session, 120, true) >= 0);
    Session.Step(3);
    Capture("drop_3m_landing");

    Session.PlacePlayer(core::WorldPosition64{SteepSlopeXM, 0.05, SteepSlopeStartZM + 1.5}, 0.0f);
    Session.SetCamera(-60.0f, 10.0f);
    Session.Step(20);
    Session.Step(60, true);
    Capture("steep_50deg");

    CHECK(Session.Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}
