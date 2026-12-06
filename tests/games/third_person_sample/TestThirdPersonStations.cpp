// Third Person Sample movement test stations (scripts/build_third_person_sample_scene.py): ledges around the step-up
// height, drop platforms, a slope steeper than the walkable limit and a patch of uneven ground.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <format>
#include <optional>
#include <string>

#include "TestGpu.h"
#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimationRuntimeComponent.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/world/TuningStore.h"

namespace {

using namespace plana;
using test::ThirdPersonSampleSession;

// Must match the station constants in scripts/build_third_person_sample_scene.py.
constexpr std::array<f64, 3> LedgeHeightsM = {0.3, 0.45, 0.6};
constexpr f64 LedgeFirstXM = 23.0;
constexpr f64 LedgeSpacingM = 2.0;
constexpr f64 LedgeStartZM = 6.0;
// Highest ledge walked onto: max_step_height_m (0.42 in content/config/character_tuning.json) plus the edge the
// capsule's round bottom rides up after the step.
constexpr f64 WalkableLedgeM = 0.5;

constexpr std::array<f64, 3> DropHeightsM = {1.0, 2.0, 3.0};
constexpr f64 DropFirstXM = 31.0;
constexpr f64 DropSpacingM = 3.0;
constexpr f64 DropPlatformStartZM = 8.0;

constexpr f64 SteepSlopeAngleDeg = 50.0;
constexpr f64 SteepSlopeXM = 25.0;
constexpr f64 SteepSlopeHeightM = 2.0;
constexpr f64 SteepSlopeStartZM = 12.0;

constexpr f64 UnevenMaxZM = -5.0;
constexpr f64 UnevenMinZM = -16.0;

[[nodiscard]] f64 LedgeXM(usize Index) {
    return LedgeFirstXM + LedgeSpacingM * static_cast<f64>(Index);
}

[[nodiscard]] f64 DropXM(usize Index) {
    return DropFirstXM + DropSpacingM * static_cast<f64>(Index);
}

[[nodiscard]] f64 SteepSlopeSurfaceM(f64 Z) {
    return std::clamp((Z - SteepSlopeStartZM) * std::tan(glm::radians(SteepSlopeAngleDeg)), 0.0, SteepSlopeHeightM);
}

// Steps one tick at a time until the player is grounded (at most MaxFrames), holding forward if asked.
[[nodiscard]] i32 StepUntilGrounded(ThirdPersonSampleSession& Session, i32 MaxFrames, bool Forward) {
    for (i32 Frame = 1; Frame <= MaxFrames; ++Frame) {
        Session.Step(1, Forward);
        if (Session.PlayerCharacter().IsGrounded) {
            return Frame;
        }
    }
    return -1;
}

[[nodiscard]] f32 LandingDropM(const ThirdPersonSampleSession& Session) {
    const auto* Runtime = Session.Engine.GetWorld().TryGet<anim::AnimationRuntimeComponent>(Session.Player);
    return Runtime != nullptr ? Runtime->Locomotion.LandingDropM : 0.0f;
}

// The foot rests on the highest ground under it, so the ankle is measured from the higher of the ground under the
// ankle and under the toes (on a slab edge one of them can be over the lower ground).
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
    Session.Step(10);

    for (usize Index = 0; Index < LedgeHeightsM.size(); ++Index) {
        const f64 HeightM = LedgeHeightsM[Index];
        INFO("ledge " << HeightM << " m");
        Session.PlacePlayer(core::WorldPosition64{LedgeXM(Index), 0.05, LedgeStartZM - 2.5}, 0.0f);
        Session.Step(20);
        Session.Step(135, true);  // about 3.5 m at the walk speed: onto the ledge, not past it
        const world::TransformComponent& Transform = Session.PlayerTransform();
        INFO("player at " << Transform.Position.X << ", " << Transform.Position.Y << ", " << Transform.Position.Z);
        if (HeightM < WalkableLedgeM) {
            CHECK(Transform.Position.Y > HeightM - 0.05);
            CHECK(Transform.Position.Z > LedgeStartZM);
        } else {
            CHECK(Transform.Position.Y < 0.1);
            CHECK(Transform.Position.Z < LedgeStartZM);
        }
    }
}

TEST_CASE(
    "Third Person Sample: standing with the capsule over a ledge edge slides off instead of hanging in the air",
    "[third_person_sample][game_project]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    Session.Step(10);
    const f64 LedgeX = LedgeXM(1);
    const f64 LedgeTopM = LedgeHeightsM[1];

    // Axis just past the edge (within perch_radius_m, 0.1 m): the character stays on the ledge.
    Session.PlacePlayer(core::WorldPosition64{LedgeX, LedgeTopM + 0.05, LedgeStartZM - 0.05}, 0.0f);
    Session.Step(60);
    CHECK(Session.PlayerTransform().Position.Y > LedgeTopM - 0.05);

    // Axis further out, the round capsule bottom still resting on the edge: it slides down to the ground.
    for (const f64 OutM : {0.15, 0.2, 0.3}) {
        INFO("axis " << OutM << " m past the edge");
        Session.PlacePlayer(core::WorldPosition64{LedgeX, LedgeTopM + 0.05, LedgeStartZM - OutM}, 0.0f);
        Session.Step(60);
        INFO("player at y " << Session.PlayerTransform().Position.Y << ", z " << Session.PlayerTransform().Position.Z);
        CHECK(Session.PlayerTransform().Position.Y < 0.05);
        CHECK(Session.PlayerCharacter().IsGrounded);
        CheckAnkleOnGround(Session, asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::LeftToes);
        CheckAnkleOnGround(Session, asset::HumanoidBoneId::RightFoot, asset::HumanoidBoneId::RightToes);
    }

    // Walking backward off the ledge and stopping right past the edge ends on the ground too.
    Session.SetCamera(180.0f, 15.0f);  // forward is -Z, off the ledge's near side
    Session.PlacePlayer(core::WorldPosition64{LedgeX, LedgeTopM + 0.05, LedgeStartZM + 0.4}, 180.0f);
    Session.Step(20);
    for (i32 Frame = 0; Frame < 120 && Session.PlayerTransform().Position.Z > LedgeStartZM - 0.15; ++Frame) {
        Session.Step(1, true);
    }
    Session.Step(60);
    INFO("stopped at y " << Session.PlayerTransform().Position.Y << ", z " << Session.PlayerTransform().Position.Z);
    CHECK(Session.PlayerTransform().Position.Y < 0.05);
    CHECK(Session.PlayerCharacter().IsGrounded);
}

TEST_CASE(
    "Third Person Sample: walking off the drop platforms lands with a hips drop",
    "[third_person_sample][game_project]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    Session.Step(10);

    std::array<f32, 3> DeepestDropM{};
    for (usize Index = 0; Index < DropHeightsM.size(); ++Index) {
        const f64 HeightM = DropHeightsM[Index];
        INFO("drop platform " << HeightM << " m");
        Session.PlacePlayer(core::WorldPosition64{DropXM(Index), HeightM + 0.05, DropPlatformStartZM + 0.8}, 0.0f);
        Session.Step(30);
        REQUIRE(Session.PlayerCharacter().IsGrounded);

        // Walk off the +Z edge (1.2 m ahead), fall, and land on the ground.
        bool LeftThePlatform = false;
        for (i32 Frame = 0; Frame < 120 && !LeftThePlatform; ++Frame) {
            Session.Step(1, true);
            LeftThePlatform = !Session.PlayerCharacter().IsGrounded;
        }
        REQUIRE(LeftThePlatform);
        REQUIRE(StepUntilGrounded(Session, 120, true) > 0);
        f32 DeepestM = 0.0f;
        for (i32 Frame = 0; Frame < 30; ++Frame) {
            Session.Step(1);
            DeepestM = std::min(DeepestM, LandingDropM(Session));
        }
        DeepestDropM[Index] = DeepestM;
        INFO("deepest hips drop " << DeepestM << " m");
        CHECK(Session.PlayerTransform().Position.Y < 0.1);
        CHECK(DeepestM < -0.02f);
    }
    // A higher fall never lands softer.
    CHECK(DeepestDropM[1] <= DeepestDropM[0] + 1e-3f);
    CHECK(DeepestDropM[2] <= DeepestDropM[1] + 1e-3f);
}

TEST_CASE(
    "Third Person Sample: the 50 degree slope cannot be walked up and is slid down",
    "[third_person_sample][game_project]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    Session.Step(10);

    // Walking into it for 4 s gets nowhere near its 2 m top.
    Session.PlacePlayer(core::WorldPosition64{SteepSlopeXM, 0.05, SteepSlopeStartZM - 1.5}, 0.0f);
    Session.Step(20);
    f64 HighestM = 0.0;
    for (i32 Chunk = 0; Chunk < 16; ++Chunk) {
        Session.Step(15, true);
        HighestM = std::max(HighestM, Session.PlayerTransform().Position.Y);
    }
    INFO("highest point reached " << HighestM << " m");
    CHECK(HighestM < 0.8);

    // Put halfway up and left alone, the character slides down.
    const f64 MiddleZ = SteepSlopeStartZM + SteepSlopeHeightM * 0.5 / std::tan(glm::radians(SteepSlopeAngleDeg));
    const f64 StartHeightM = SteepSlopeSurfaceM(MiddleZ);
    Session.PlacePlayer(core::WorldPosition64{SteepSlopeXM, StartHeightM + 0.05, MiddleZ}, 0.0f);
    Session.Step(90);
    INFO("height after 1.5 s " << Session.PlayerTransform().Position.Y << " m, started at " << StartHeightM << " m");
    CHECK(Session.PlayerTransform().Position.Y < StartHeightM - 0.3);
}

TEST_CASE(
    "Third Person Sample: the player crosses the uneven ground and stands on it with both feet",
    "[third_person_sample][game_project][ik]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    Session.SetCamera(180.0f, 15.0f);  // forward is -Z, into the patch behind the start
    Session.Step(10);

    // Walk through the whole patch (11 m deep) in 9 s; the slabs and pebbles never stop the character.
    Session.PlacePlayer(core::WorldPosition64{0.0, 0.05, UnevenMaxZM + 1.5}, 180.0f);
    Session.Step(20);
    i32 GroundedChunks = 0;
    constexpr i32 ChunkCount = 36;
    for (i32 Chunk = 0; Chunk < ChunkCount; ++Chunk) {
        Session.Step(15, true);
        GroundedChunks += Session.PlayerCharacter().IsGrounded ? 1 : 0;
    }
    INFO("ended at z " << Session.PlayerTransform().Position.Z << ", grounded " << GroundedChunks << "/" << ChunkCount);
    CHECK(Session.PlayerTransform().Position.Z < UnevenMinZM + 1.0);
    CHECK(GroundedChunks >= ChunkCount * 3 / 4);

    // Standing still at spots across the patch, foot IK puts each ankle on whatever is under it.
    constexpr std::array<std::array<f64, 2>, 5> Spots = {
        {{-2.0, -7.0}, {1.5, -8.5}, {0.0, -10.5}, {-1.0, -12.5}, {2.5, -14.0}}
    };
    for (const std::array<f64, 2>& Spot : Spots) {
        INFO("standing at x " << Spot[0] << ", z " << Spot[1]);
        Session.PlacePlayer(core::WorldPosition64{Spot[0], 0.3, Spot[1]}, 180.0f);
        Session.Step(45);
        CHECK(Session.PlayerCharacter().IsGrounded);
        CHECK(Session.PlayerFootPlacement().Active);
        CheckAnkleOnGround(Session, asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::LeftToes);
        CheckAnkleOnGround(Session, asset::HumanoidBoneId::RightFoot, asset::HumanoidBoneId::RightToes);
    }
}

TEST_CASE(
    "Third Person Sample: movement station frames for review",
    "[third_person_sample][game_project][render][gpu]"
) {
    if (!test::IsTestImageDirectorySet()) {
        SKIP("Review frames are rendered only when PLANA_TEST_IMAGE_DIR collects them");
    }
    ThirdPersonSampleSession Session(true);
    if (!Session.Initialized) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping movement station capture");
        return;
    }
    Session.Engine.GetTuning().EditEngineParams([](world::EngineTuningParams& Params) {
        Params.AutoExposureEnabled = false;
    });
    Session.Step(10);
    const auto Capture = [&Session](const char* Name) {
        render::ImageRgba8 Image;
        REQUIRE(Session.Engine.RenderAndCaptureOffscreen(Image, true));
        CHECK_FALSE(Image.Pixels.empty());
        (void)test::SaveTestImage(std::format("third_person_stations_{}", Name), Image);
    };

    // Ledges: the player on the 0.45 m ledge, the 0.6 m one beside it.
    Session.PlacePlayer(core::WorldPosition64{LedgeXM(1), LedgeHeightsM[1] + 0.05, LedgeStartZM + 1.0}, 0.0f);
    Session.SetCamera(30.0f, 18.0f);
    Session.Step(45);
    Capture("ledges");

    // Ledge edge: the player placed with its capsule axis 0.2 m past the 0.45 m ledge's edge, seen from the side.
    Session.PlacePlayer(core::WorldPosition64{LedgeXM(1), LedgeHeightsM[1] + 0.05, LedgeStartZM - 0.2}, 0.0f);
    Session.SetCamera(-90.0f, 8.0f);
    Session.Step(60);
    Capture("ledge_edge");

    // Drop: from the side, just after landing from the 3 m platform.
    Session.PlacePlayer(core::WorldPosition64{DropXM(2), DropHeightsM[2] + 0.05, DropPlatformStartZM + 0.8}, 0.0f);
    Session.SetCamera(-90.0f, 8.0f);
    Session.Step(30);
    for (i32 Frame = 0; Frame < 120 && Session.PlayerCharacter().IsGrounded; ++Frame) {
        Session.Step(1, true);
    }
    (void)StepUntilGrounded(Session, 120, true);
    Session.Step(3);
    Capture("drop_3m_landing");

    // Steep slope: the player at its foot, walking into it.
    Session.PlacePlayer(core::WorldPosition64{SteepSlopeXM, 0.05, SteepSlopeStartZM - 1.5}, 0.0f);
    Session.SetCamera(-60.0f, 10.0f);
    Session.Step(20);
    Session.Step(60, true);
    Capture("steep_50deg");

    // Uneven ground: standing in the patch, seen from the front.
    Session.PlacePlayer(core::WorldPosition64{0.0, 0.3, -10.5}, 180.0f);
    Session.SetCamera(0.0f, 20.0f);
    Session.Step(45);
    Capture("uneven_ground");

    CHECK(Session.Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}
