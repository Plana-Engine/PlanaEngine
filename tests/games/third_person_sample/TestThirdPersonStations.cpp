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
    "Third Person Sample: the 0.3 and 0.45 m ledges are walked onto, the 0.6 m one blocks",
    "[third_person_sample][game_project]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    test::SpawnMovementStations(Session.Engine.GetWorld());
    Session.Step(10);
    constexpr f64 WalkToLedgeM = 3.5;
    world::World& World = Session.Engine.GetWorld();
    const auto& Controller = World.Get<physics::CharacterControllerComponent>(Session.Player);
    const f64 WalkMps = Controller.WalkSpeedMps;
    const f64 AccelerationSec = WalkMps / Controller.GroundAccelerationMps2;
    const f64 WalkSec = AccelerationSec + (WalkToLedgeM - 0.5 * WalkMps * AccelerationSec) / WalkMps;
    const i32 WalkTicks =
        static_cast<i32>(std::ceil(WalkSec / std::as_const(World).TryGetResource<world::FixedTime>()->DeltaSec));

    for (usize Index = 0; Index < LedgeHeightsM.size(); ++Index) {
        const f64 HeightM = LedgeHeightsM[Index];
        INFO("ledge " << HeightM << " m");
        Session.PlacePlayer(core::WorldPosition64{LedgeXM(Index), 0.05, LedgeStartZM + 2.5}, 0.0f);
        Session.Step(20);
        Session.Step(WalkTicks, true);
        const world::TransformComponent& Transform = Session.PlayerTransform();
        INFO("player at " << Transform.Position.X << ", " << Transform.Position.Y << ", " << Transform.Position.Z);
        if (HeightM < WalkableLedgeM) {
            CHECK(Transform.Position.Y > HeightM - 0.05);
            CHECK(Transform.Position.Z < LedgeStartZM);
        } else {
            CHECK(Transform.Position.Y < 0.1);
            CHECK(Transform.Position.Z > LedgeStartZM);
        }
    }
}

TEST_CASE(
    "Third Person Sample: standing with the capsule over a ledge edge slides off instead of hanging in the air",
    "[third_person_sample][game_project]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    test::SpawnMovementStations(Session.Engine.GetWorld());
    Session.Step(10);
    const f64 LedgeX = LedgeXM(1);
    const f64 LedgeTopM = LedgeHeightsM[1];

    Session.PlacePlayer(core::WorldPosition64{LedgeX, LedgeTopM + 0.05, LedgeStartZM + 0.05}, 0.0f);
    Session.Step(60);
    CHECK(Session.PlayerTransform().Position.Y > LedgeTopM - 0.05);

    for (const f64 OutM : {0.15, 0.2, 0.3}) {
        INFO("axis " << OutM << " m past the edge");
        Session.PlacePlayer(core::WorldPosition64{LedgeX, LedgeTopM + 0.05, LedgeStartZM + OutM}, 0.0f);
        Session.Step(60);
        INFO("player at y " << Session.PlayerTransform().Position.Y << ", z " << Session.PlayerTransform().Position.Z);
        CHECK(Session.PlayerTransform().Position.Y < 0.05);
        CHECK(Session.PlayerCharacter().IsGrounded);
        CheckAnkleOnGround(Session, asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::LeftToes);
        CheckAnkleOnGround(Session, asset::HumanoidBoneId::RightFoot, asset::HumanoidBoneId::RightToes);
    }

    Session.SetCamera(180.0f, 15.0f);  // forward is +Z, off the ledge's near side
    Session.PlacePlayer(core::WorldPosition64{LedgeX, LedgeTopM + 0.05, LedgeStartZM - 0.4}, 180.0f);
    Session.Step(20);
    for (i32 Frame = 0; Frame < 120 && Session.PlayerTransform().Position.Z < LedgeStartZM + 0.15; ++Frame) {
        Session.Step(1, true);
    }
    Session.Step(60);
    INFO("stopped at y " << Session.PlayerTransform().Position.Y << ", z " << Session.PlayerTransform().Position.Z);
    CHECK(Session.PlayerTransform().Position.Y < 0.05);
    CHECK(Session.PlayerCharacter().IsGrounded);
}

TEST_CASE(
    "Third Person Sample: the 50 degree slope cannot be walked up and is slid down",
    "[third_person_sample][game_project]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    test::SpawnMovementStations(Session.Engine.GetWorld());
    Session.Step(10);

    Session.PlacePlayer(core::WorldPosition64{SteepSlopeXM, 0.05, SteepSlopeStartZM + 1.5}, 0.0f);
    Session.Step(20);
    f64 HighestM = 0.0;
    for (i32 Chunk = 0; Chunk < 16; ++Chunk) {
        Session.Step(15, true);
        HighestM = std::max(HighestM, Session.PlayerTransform().Position.Y);
    }
    INFO("highest point reached " << HighestM << " m");
    CHECK(HighestM < 0.8);

    const f64 MiddleZ = SteepSlopeStartZM - SteepSlopeHeightM * 0.5 / std::tan(glm::radians(SteepSlopeAngleDeg));
    const f64 StartHeightM = SteepSlopeSurfaceM(MiddleZ);
    Session.PlacePlayer(core::WorldPosition64{SteepSlopeXM, StartHeightM + 0.05, MiddleZ}, 0.0f);
    Session.Step(90);
    INFO("height after 1.5 s " << Session.PlayerTransform().Position.Y << " m, started at " << StartHeightM << " m");
    CHECK(Session.PlayerTransform().Position.Y < StartHeightM - 0.3);
}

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
    REQUIRE(Session.Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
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
