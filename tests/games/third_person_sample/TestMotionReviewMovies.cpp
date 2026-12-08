// Review movies of the Third Person Sample player for judging motion without a GPU PC: the same moves the motion
// quality metrics drive (ThirdPersonMotionScenarios.h, TestMotionQuality.cpp), recorded with the offline movie
// recorder (cli::MovieRecorder) once per animation graph profile, from a camera that follows the player from the
// front-left side. Runs only when PLANA_REVIEW_MOVIE_DIR names a folder; CI sets it for pull requests that touch
// animation, encodes the folders into side-by-side MP4s (scripts/encode_movie.py) and uploads them.

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "TestGpu.h"
#include "ThirdPersonMotionScenarios.h"
#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/cli/MovieWriter.h"
#include "plana/core/Math.h"
#include "plana/platform/Process.h"
#include "plana/world/Components.h"

#if defined(PLANA_TEST_CONTENT_DIR)

namespace {

using namespace plana;
using test::ThirdPersonSampleSession;
using namespace test::motion_scenarios;

// Each side of the side-by-side movie.
constexpr u32 MovieWidth = 480;
constexpr u32 MovieHeight = 270;
// Review camera: offset from the player (front-left, above), the point it looks at above the feet, and how fast it
// catches up with the player (share of the gap closed per frame) so steps do not shake the view.
constexpr glm::dvec3 CameraOffsetM{-2.6, 1.3, 2.4};
constexpr f64 LookAtHeightM = 0.9;
constexpr f64 CameraFollowShare = 0.12;

// A camera of its own, so the game's spring-arm camera (whose yaw the stick input follows) moves exactly as in the
// metrics run.
class ReviewCamera final {
public:
    explicit ReviewCamera(ThirdPersonSampleSession& Sample)
        : Session(Sample) {
        world::World& WorldRef = Session.Engine.GetWorld();
        const world::EntityId GameCamera = WorldRef.FindEntityByName("PlayerCamera");
        const auto* GameCameraComponent = WorldRef.TryGet<world::CameraComponent>(GameCamera);
        REQUIRE(GameCameraComponent != nullptr);
        // A higher Order makes this the active camera while the game camera keeps running.
        world::CameraComponent Copy = *GameCameraComponent;
        Copy.Order = GameCameraComponent->Order + 1;
        Camera = WorldRef.Spawn("MotionReviewCamera");
        WorldRef.AddOrReplace<world::TransformComponent>(Camera);
        WorldRef.AddOrReplace<world::CameraComponent>(Camera, Copy);
        if (const auto* Projection = WorldRef.TryGet<world::ProjectionComponent>(GameCamera); Projection != nullptr) {
            const world::ProjectionComponent ProjectionCopy = *Projection;
            WorldRef.AddOrReplace<world::ProjectionComponent>(Camera, ProjectionCopy);
        }
        if (const auto* Exposure = WorldRef.TryGet<world::ExposureComponent>(GameCamera); Exposure != nullptr) {
            const world::ExposureComponent ExposureCopy = *Exposure;
            WorldRef.AddOrReplace<world::ExposureComponent>(Camera, ExposureCopy);
        }
    }

    // Moves toward the player; Snap jumps there and tells the renderer the view was cut.
    void Follow(bool Snap) {
        const core::WorldPosition64& Player = Session.PlayerTransform().Position;
        const glm::dvec3 PlayerPosition{Player.X, Player.Y, Player.Z};
        const glm::dvec3 Target = PlayerPosition + CameraOffsetM;
        Position = Snap ? Target : Position + (Target - Position) * CameraFollowShare;
        const glm::dvec3 Look = glm::normalize(PlayerPosition + glm::dvec3{0.0, LookAtHeightM, 0.0} - Position);
        // Cameras face local +Z (AGENTS.md rule `axis-convention`): yaw about +Y from +Z, then pitch about +X, which
        // tips +Z toward -Y for a positive angle.
        const auto YawRad = static_cast<f32>(std::atan2(Look.x, Look.z));
        const auto PitchRad = static_cast<f32>(-std::asin(Look.y));
        world::World& WorldRef = Session.Engine.GetWorld();
        auto* Transform = WorldRef.TryGet<world::TransformComponent>(Camera);
        REQUIRE(Transform != nullptr);
        Transform->Position = core::WorldPosition64{Position.x, Position.y, Position.z};
        Transform->Rotation = glm::angleAxis(YawRad, core::Vec3{0.0f, 1.0f, 0.0f}) *
            glm::angleAxis(PitchRad, core::Vec3{1.0f, 0.0f, 0.0f});
        if (Snap) {
            WorldRef.TryGet<world::CameraComponent>(Camera)->MarkCut();
        }
    }

private:
    ThirdPersonSampleSession& Session;
    world::EntityId Camera{};
    glm::dvec3 Position{0.0};
};

// Drives the scenarios with the recorder saving every frame; the second of standing still that starts each scenario
// (after the player is teleported) is left out.
class ReviewRun final {
public:
    ReviewRun(ThirdPersonSampleSession& Sample, cli::MovieRecorder& MovieRecorder)
        : Session(Sample)
        , Recorder(MovieRecorder)
        , Camera(Sample) {
        HookId = Session.Engine.RegisterFrameBoundaryHook([this] {
            (void)Recorder.CaptureNewFrames();
            Camera.Follow(false);
        });
    }
    ~ReviewRun() {
        Session.Engine.UnregisterFrameBoundaryHook(HookId);
    }
    ReviewRun(const ReviewRun&) = delete;
    ReviewRun& operator=(const ReviewRun&) = delete;

    void Start(const glm::dvec3& Position, f32 YawDeg) {
        (void)Recorder.CaptureNewFrames();
        Recorder.SetPaused(true);
        StartScenario(Session, Position, YawDeg);
        (void)Recorder.CaptureNewFrames();
        Camera.Follow(true);
        Recorder.SetPaused(false);
    }

    void Hold(const StickHold& Input) {
        Session.StepWithStick(Input.Ticks, Input.MoveAxis, Input.Sprint);
    }

    void HoldUntilZ(const StickHold& Input, f64 TargetZM, bool Increasing, i32 MaxTicks) {
        for (i32 Tick = 0; Tick < MaxTicks; ++Tick) {
            const f64 ZM = Session.PlayerTransform().Position.Z;
            if (Increasing ? ZM >= TargetZM : ZM <= TargetZM) {
                return;
            }
            Session.StepWithStick(1, Input.MoveAxis, Input.Sprint);
        }
        FAIL("the player did not reach z = " << TargetZM << " m in " << MaxTicks << " ticks");
    }

private:
    ThirdPersonSampleSession& Session;
    cli::MovieRecorder& Recorder;
    ReviewCamera Camera;
    u64 HookId = 0;
};

// The moves of TestMotionQuality.cpp (MeasureGait walk, MeasureTurn walk_turn90 and sprint_turn180, MeasureStairs
// stairs_up_walk, MeasureSlope slope20_up_walk) with the same inputs, about 21 s in all.
void PlayScenarios(ReviewRun& Run) {
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
    Run.Hold({.Ticks = 60, .MoveAxis = StickForward});
    Run.Hold({.Ticks = 180, .MoveAxis = StickForward});
    Run.Hold({.Ticks = 120});

    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM + 10.0}, 0.0f);
    Run.Hold({.Ticks = 90, .MoveAxis = StickForward});
    Run.Hold({.Ticks = 120, .MoveAxis = StickRight});

    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM + 10.0}, 0.0f);
    Run.Hold({.Ticks = 90, .MoveAxis = StickForward, .Sprint = true});
    Run.Hold({.Ticks = 120, .MoveAxis = StickBack, .Sprint = true});

    Run.Start(glm::dvec3{StairsXM, 0.05, 1.0}, 0.0f);
    Run.HoldUntilZ({.MoveAxis = StickForward}, 7.0, true, 600);

    Run.Start(glm::dvec3{SlopeXM, 0.05, 6.0}, 0.0f);
    Run.HoldUntilZ({.MoveAxis = StickForward}, SlopeTopZM + 0.5, true, 600);
}

// Records the scenarios with the player's animation graph profile (and character tuning profile, empty = the
// scene's own) into MovieRoot/<Profile>.
void RecordProfile(const std::filesystem::path& MovieRoot, std::string_view Profile, std::string_view Tuning = {}) {
    ThirdPersonSampleSession Session(true, MovieWidth, MovieHeight, true);
    if (!Session.Initialized || !Session.Engine.IsGraphicsActive()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the motion review movies");
    }
    REQUIRE(Session.Player.IsValid());
    auto* Animator = Session.Engine.GetWorld().TryGet<anim::AnimatorComponent>(Session.Player);
    REQUIRE(Animator != nullptr);
    Animator->AnimationGraphProfile = std::string(Profile);
    if (!Tuning.empty()) {
        auto* Character = Session.Engine.GetWorld().TryGet<physics::CharacterControllerComponent>(Session.Player);
        REQUIRE(Character != nullptr);
        Character->TuningProfile = std::string(Tuning);
    }
    Session.Step(10);

    const std::filesystem::path Directory = MovieRoot / std::string(Profile);
    std::error_code RemoveError;
    std::filesystem::remove_all(Directory, RemoveError);
    cli::MovieRecorder Recorder;
    REQUIRE(Recorder.Start(Session.Engine, Directory));
    {
        ReviewRun Run(Session, Recorder);
        PlayScenarios(Run);
        (void)Recorder.CaptureNewFrames();
    }
    const cli::MovieWriteResult Result = Recorder.Finish();
    INFO(Result.ErrorMessage);
    REQUIRE(Result.Ok);
    REQUIRE(Result.FramesWritten > 600u);
}

[[nodiscard]] std::filesystem::path ReviewMovieRoot() {
    return platform::ReadEnvironmentVariable("PLANA_REVIEW_MOVIE_DIR");
}

}  // namespace

TEST_CASE(
    "Third Person Sample: motion review movie, blend space",
    "[game_project][third_person_sample][anim][review_movie]"
) {
    const std::filesystem::path MovieRoot = ReviewMovieRoot();
    if (MovieRoot.empty()) {
        SKIP("Review movies are rendered only when PLANA_REVIEW_MOVIE_DIR collects them");
    }
    RecordProfile(MovieRoot / "motion", "default");
}

TEST_CASE(
    "Third Person Sample: motion review movie, motion matching",
    "[game_project][third_person_sample][anim][review_movie]"
) {
    const std::filesystem::path MovieRoot = ReviewMovieRoot();
    if (MovieRoot.empty()) {
        SKIP("Review movies are rendered only when PLANA_REVIEW_MOVIE_DIR collects them");
    }
    RecordProfile(MovieRoot / "motion", "motion_matching_o3de", "motion_matching_o3de");
}

#endif
