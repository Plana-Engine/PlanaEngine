// Third Person Sample slope station (game://scenes/third_person_sample.scene.json): the player
// walks up each slope, and foot placement IK puts both feet on the sloped ground (ankle height and toe tilt).

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include "TestGpu.h"
#include "ThirdPersonSampleSession.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/world/Time.h"

namespace {

using namespace plana;
using test::ThirdPersonSampleSession;

// Must match the slopes in game://scenes/third_person_sample.scene.json.
constexpr std::array<f32, 3> SlopeAnglesDeg = {10.0f, 20.0f, 30.0f};
constexpr f64 SlopeWidthM = 3.0;
constexpr f64 SlopeFirstXM = -12.0;
constexpr f64 SlopeTopM = 1.5;
constexpr f64 SlopeTopZM = -12.0;

[[nodiscard]] f64 SlopeTangent(usize SlopeIndex) {
    return std::tan(glm::radians(static_cast<f64>(SlopeAnglesDeg[SlopeIndex])));
}

[[nodiscard]] f64 SlopeCenterXM(usize SlopeIndex) {
    return SlopeFirstXM - SlopeWidthM * static_cast<f64>(SlopeIndex);
}

[[nodiscard]] f64 SlopeStartZM(usize SlopeIndex) {
    return SlopeTopZM + SlopeTopM / SlopeTangent(SlopeIndex);
}

// Height of the station's walkable surface at (X, Z): a slope rising toward -Z, then the platform; 0 elsewhere.
[[nodiscard]] f64 SurfaceHeightM(f64 X, f64 Z) {
    for (usize SlopeIndex = 0; SlopeIndex < SlopeAnglesDeg.size(); ++SlopeIndex) {
        if (std::abs(X - SlopeCenterXM(SlopeIndex)) <= SlopeWidthM * 0.5) {
            return std::clamp((SlopeStartZM(SlopeIndex) - Z) * SlopeTangent(SlopeIndex), 0.0, SlopeTopM);
        }
    }
    return 0.0;
}

// Places the player on the station surface at (X, Z), facing YawDeg (0 = -Z, uphill on every slope).
void PlaceOnSurface(ThirdPersonSampleSession& Session, f64 X, f64 Z, f32 YawDeg) {
    Session.PlacePlayer(core::WorldPosition64{X, SurfaceHeightM(X, Z) + 0.05, Z}, YawDeg);
}

// Height of a bone above the station surface right under it.
[[nodiscard]] std::optional<f64> BoneHeightAboveSurfaceM(
    const ThirdPersonSampleSession& Session,
    asset::HumanoidBoneId Bone
) {
    const std::optional<core::WorldPosition64> Position = Session.BoneWorldPosition(Bone);
    if (!Position.has_value()) {
        return std::nullopt;
    }
    return Position->Y - SurfaceHeightM(Position->X, Position->Z);
}

// Steps until both feet hold still (the character may take a settling step after being placed), at most MaxSec.
void StepUntilFeetStill(ThirdPersonSampleSession& Session, f64 MaxSec) {
    constexpr f64 StillSpeedMps = 0.05;
    constexpr i32 ProbeTicks = 3;
    const f64 ProbeSec =
        ProbeTicks * std::as_const(Session.Engine.GetWorld()).TryGetResource<world::FixedTime>()->DeltaSec;
    const auto Feet = [&Session] {
        const std::optional<core::WorldPosition64> Left = Session.BoneWorldPosition(asset::HumanoidBoneId::LeftFoot);
        const std::optional<core::WorldPosition64> Right = Session.BoneWorldPosition(asset::HumanoidBoneId::RightFoot);
        REQUIRE(Left.has_value());
        REQUIRE(Right.has_value());
        return std::array{*Left, *Right};
    };
    const auto Distance = [](const core::WorldPosition64& A, const core::WorldPosition64& B) {
        return std::hypot(A.X - B.X, A.Y - B.Y, A.Z - B.Z);
    };
    const auto Probes = static_cast<i32>(std::ceil(MaxSec / ProbeSec));
    std::array<core::WorldPosition64, 2> Before = Feet();
    for (i32 Probe = 0; Probe < Probes; ++Probe) {
        Session.Step(ProbeTicks);
        const std::array<core::WorldPosition64, 2> After = Feet();
        if (Distance(After[0], Before[0]) < StillSpeedMps * ProbeSec &&
            Distance(After[1], Before[1]) < StillSpeedMps * ProbeSec) {
            return;
        }
        Before = After;
    }
    FAIL("the feet did not hold still within " << MaxSec << " s");
}

// Checks one foot of the player standing still on a slope: ankle just above the ground, toes not inside it.
void CheckFootOnSlope(const ThirdPersonSampleSession& Session, asset::HumanoidBoneId Foot, asset::HumanoidBoneId Toes) {
    const std::optional<f64> AnkleHeightM = BoneHeightAboveSurfaceM(Session, Foot);
    if (!AnkleHeightM.has_value()) {
        FAIL("the avatar maps no foot bone");
        return;
    }
    INFO("ankle height above the slope " << *AnkleHeightM << " m");
    CHECK(*AnkleHeightM > -0.02);
    CHECK(*AnkleHeightM < 0.18);
    // Without the ankle turned to the slope normal, the toes of the uphill foot would sink into a 30 degree slope.
    if (const std::optional<f64> ToesHeightM = BoneHeightAboveSurfaceM(Session, Toes); ToesHeightM.has_value()) {
        INFO("toes height above the slope " << *ToesHeightM << " m");
        CHECK(*ToesHeightM > -0.03);
        CHECK(*ToesHeightM < 0.15);
    }
}

}  // namespace

TEST_CASE(
    "Third Person Sample: the player walks up every slope of the slope station",
    "[third_person_sample][game_project]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Player.IsValid());
    Session.Step(10);

    for (usize SlopeIndex = 0; SlopeIndex < SlopeAnglesDeg.size(); ++SlopeIndex) {
        INFO("slope " << SlopeAnglesDeg[SlopeIndex] << " degrees");
        const f64 X = SlopeCenterXM(SlopeIndex);
        PlaceOnSurface(Session, X, SlopeStartZM(SlopeIndex) + 1.0, 0.0f);
        Session.Step(20);

        // Walk forward (-Z with the yaw-0 camera) until the player reaches the platform, at most 12 s.
        const world::TransformComponent& Transform = Session.PlayerTransform();
        bool FootIkSeenOnSlope = false;
        for (i32 Chunk = 0; Chunk < 48 && Transform.Position.Z > SlopeTopZM - 1.0; ++Chunk) {
            Session.Step(15, true);
            const anim::FootPlacementRuntimeComponent& Foot = Session.PlayerFootPlacement();
            const bool OnSlope = Transform.Position.Y > 0.2 && Transform.Position.Z > SlopeTopZM + 0.5;
            FootIkSeenOnSlope = FootIkSeenOnSlope || (OnSlope && Foot.Active && Foot.Weight > 0.4f);
        }
        INFO("player at " << Transform.Position.X << ", " << Transform.Position.Y << ", " << Transform.Position.Z);
        CHECK(Transform.Position.Z <= SlopeTopZM - 1.0);
        CHECK(Transform.Position.Y > SlopeTopM - 0.1);
        CHECK(FootIkSeenOnSlope);
    }
}

TEST_CASE(
    "Third Person Sample: foot placement IK puts both feet on each slope",
    "[third_person_sample][game_project][ik]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    Session.Step(10);

    for (usize SlopeIndex = 0; SlopeIndex < SlopeAnglesDeg.size(); ++SlopeIndex) {
        const f32 AngleDeg = SlopeAnglesDeg[SlopeIndex];
        INFO("slope " << AngleDeg << " degrees, standing uphill");
        const f64 MiddleZ = (SlopeStartZM(SlopeIndex) + SlopeTopZM) * 0.5;
        PlaceOnSurface(Session, SlopeCenterXM(SlopeIndex), MiddleZ, 0.0f);
        Session.Step(45);
        StepUntilFeetStill(Session, 3.0);

        const anim::FootPlacementRuntimeComponent& Foot = Session.PlayerFootPlacement();
        CHECK(Session.PlayerCharacter().IsGrounded);
        CHECK(Foot.Active);
        CHECK(Foot.Weight > 0.7f);
        // The ground normal handed to the ankle tilts by the slope angle.
        const f32 ExpectedNormalY = std::cos(glm::radians(AngleDeg));
        CHECK(std::abs(Foot.LeftFootNormalModel.y - ExpectedNormalY) < 0.02f);
        CHECK(std::abs(Foot.RightFootNormalModel.y - ExpectedNormalY) < 0.02f);
        CheckFootOnSlope(Session, asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::LeftToes);
        CheckFootOnSlope(Session, asset::HumanoidBoneId::RightFoot, asset::HumanoidBoneId::RightToes);
    }

    // Standing across the 20 degree slope (facing +X): one foot is higher than the other and the pelvis drops so the
    // lower foot still reaches the ground.
    INFO("20 degree slope, standing across it");
    PlaceOnSurface(Session, SlopeCenterXM(1), (SlopeStartZM(1) + SlopeTopZM) * 0.5, -90.0f);
    Session.Step(45);
    StepUntilFeetStill(Session, 3.0);
    const anim::FootPlacementRuntimeComponent& Foot = Session.PlayerFootPlacement();
    CHECK(Foot.Active);
    CHECK(std::abs(Foot.LeftFootTargetModel.y - Foot.RightFootTargetModel.y) > 0.03f);
    CHECK(Foot.PelvisHeightOffsetM < -0.01f);
    CheckFootOnSlope(Session, asset::HumanoidBoneId::LeftFoot, asset::HumanoidBoneId::LeftToes);
    CheckFootOnSlope(Session, asset::HumanoidBoneId::RightFoot, asset::HumanoidBoneId::RightToes);
}

TEST_CASE("Third Person Sample: slope station frames for review", "[third_person_sample][game_project][render][gpu]") {
    if (!test::IsTestImageDirectorySet()) {
        SKIP("Review frames are rendered only when PLANA_TEST_IMAGE_DIR collects them");
    }
    struct SlopeShot {
        std::string Name;
        usize SlopeIndex = 0;
        f32 PlayerYawDeg = 0.0f;
        f32 CameraYawDeg = 0.0f;
        f32 CameraPitchDeg = 0.0f;
    };
    // Camera yaw -90 looks toward +X from the open -X side; the side view shows how the feet meet each slope, and
    // across_20deg faces the player toward that camera, one foot uphill and one downhill.
    const std::array<SlopeShot, 5> Shots = {{
        {.Name = "overview", .SlopeIndex = 1, .PlayerYawDeg = 0.0f, .CameraYawDeg = 0.0f, .CameraPitchDeg = 14.0f},
        {.Name = "side_10deg", .SlopeIndex = 0, .PlayerYawDeg = 0.0f, .CameraYawDeg = -90.0f, .CameraPitchDeg = 4.0f},
        {.Name = "side_20deg", .SlopeIndex = 1, .PlayerYawDeg = 0.0f, .CameraYawDeg = -90.0f, .CameraPitchDeg = 4.0f},
        {.Name = "side_30deg", .SlopeIndex = 2, .PlayerYawDeg = 0.0f, .CameraYawDeg = -90.0f, .CameraPitchDeg = 4.0f},
        {.Name = "across_20deg",
         .SlopeIndex = 1,
         .PlayerYawDeg = 90.0f,
         .CameraYawDeg = -90.0f,
         .CameraPitchDeg = 6.0f},
    }};

    ThirdPersonSampleSession Session(true);
    if (!Session.Initialized) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping slope station capture");
        return;
    }
    REQUIRE(Session.Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    Session.Step(10);

    for (const SlopeShot& Shot : Shots) {
        INFO(Shot.Name);
        const bool Overview = Shot.Name == "overview";
        const f64 Z = Overview ? SlopeStartZM(0) + 1.5 : (SlopeStartZM(Shot.SlopeIndex) + SlopeTopZM) * 0.5;
        PlaceOnSurface(Session, SlopeCenterXM(Shot.SlopeIndex), Z, Shot.PlayerYawDeg);
        Session.SetCamera(Shot.CameraYawDeg, Shot.CameraPitchDeg);
        Session.Step(45);
        render::ImageRgba8 Image;
        REQUIRE(Session.Engine.RenderAndCaptureOffscreen(Image, true));
        CHECK_FALSE(Image.Pixels.empty());
        (void)test::SaveTestImage(std::format("third_person_slopes_{}", Shot.Name), Image);
    }
    CHECK(Session.Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}
