// Review movies of the Third Person Sample player for judging motion without a GPU PC: the same moves the motion
// quality metrics drive (ThirdPersonMotionScenarios.h, TestMotionQuality.cpp), recorded with the offline movie
// recorder (cli::MovieRecorder) once per animation graph profile, from a camera that follows the player from the
// front-left side. Runs only when PLANA_REVIEW_MOVIE_DIR names a folder; CI sets it for pull requests that touch
// animation, encodes the folders into side-by-side MP4s (scripts/encode_movie.py) and uploads them. With
// PLANA_MOTION_VARIANTS_DIR set, one more test records each variant file of that folder (tests/support/MotionVariant.h)
// into PLANA_MOTION_RESULT_DIR/<id>.movie/ for scripts/motion_variants.py. Beside each movie folder <name>.movie (or
// <name>) a <name>.timeline.json holds one sample per saved frame (MovieTimeline) for the comparison page's graph.

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "MotionVariant.h"
#include "TestGpu.h"
#include "ThirdPersonMotionScenarios.h"
#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/cli/MovieWriter.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/platform/Process.h"
#include "plana/render_extract/RenderLookTuning.h"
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
constexpr glm::dvec3 CameraOffsetM{2.6, 1.3, -2.4};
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
        // Cameras face local -Z (AGENTS.md rule `axis-convention`): yaw about +Y, then pitch about -X
        // (core::Axis::Right negated), which tips the forward axis toward -Y for a positive angle.
        const f32 YawRad = core::YawOf(core::Vec3{static_cast<f32>(Look.x), 0.0f, static_cast<f32>(Look.z)});
        const auto PitchRad = static_cast<f32>(-std::asin(Look.y));
        world::World& WorldRef = Session.Engine.GetWorld();
        auto* Transform = WorldRef.TryGet<world::TransformComponent>(Camera);
        REQUIRE(Transform != nullptr);
        Transform->Position = core::WorldPosition64{Position.x, Position.y, Position.z};
        Transform->Rotation = glm::angleAxis(YawRad, core::Axis::Up) * glm::angleAxis(PitchRad, -core::Axis::Right);
        if (Snap) {
            WorldRef.TryGet<world::CameraComponent>(Camera)->MarkCut();
        }
    }

private:
    ThirdPersonSampleSession& Session;
    world::EntityId Camera{};
    glm::dvec3 Position{0.0};
};

// What the comparison page draws under a review movie (scripts/motion_variants.py), one sample per saved frame: the
// height of each foot above the ground below it, the capsule's planar speed, the animation playing, and how far the
// hips moved against the capsule since the frame before (a snap of the body shows as a spike). Each scenario starts a
// segment named after the motion quality scenarios (TestMotionQuality.cpp) whose worst moments its frames show.
class MovieTimeline final {
public:
    void BeginSegment(std::vector<std::string> Scenarios, usize FirstFrame) {
        core::Json Segment = core::Json::MakeObject();
        core::Json Names = core::Json::MakeArray();
        for (std::string& Name : Scenarios) {
            Names.PushBack(std::move(Name));
        }
        Segment["scenarios"] = std::move(Names);
        Segment["first_frame"] = static_cast<i64>(FirstFrame);
        Segments.PushBack(std::move(Segment));
        HasPrevious = false;
    }

    void AddFrame(const ThirdPersonSampleSession& Session) {
        const core::WorldPosition64& Capsule = Session.PlayerTransform().Position;
        const glm::dvec3 CapsuleM{Capsule.X, Capsule.Y, Capsule.Z};
        core::Json Sample = core::Json::MakeObject();
        Sample["left_foot_cm"] = FootAboveGroundCm(Session, asset::HumanoidBoneId::LeftFoot);
        Sample["right_foot_cm"] = FootAboveGroundCm(Session, asset::HumanoidBoneId::RightFoot);
        Sample["speed_mps"] = Rounded(Session.PlayerCharacter().HorizontalSpeedMps);
        Sample["animation"] = DescribeAnimation(Session, AnimationNames);
        glm::dvec3 HipsOffsetM{0.0};
        if (const std::optional<core::WorldPosition64> Hips = Session.BoneWorldPosition(asset::HumanoidBoneId::Hips)) {
            HipsOffsetM = glm::dvec3{Hips->X, Hips->Y, Hips->Z} - CapsuleM;
        }
        Sample["body_pop_cm"] = HasPrevious ? Rounded(100.0 * glm::length(HipsOffsetM - PreviousHipsOffsetM)) : 0.0;
        PreviousHipsOffsetM = HipsOffsetM;
        HasPrevious = true;
        Frames.PushBack(std::move(Sample));
    }

    [[nodiscard]] usize FrameCount() const {
        return Frames.Size();
    }

    void Write(const std::filesystem::path& Path) const {
        core::Json Timeline = core::Json::MakeObject();
        Timeline["frame_sec"] = 1.0 / 60.0;
        Timeline["segments"] = Segments;
        Timeline["frames"] = Frames;
        std::ofstream File(Path, std::ios::binary | std::ios::trunc);
        REQUIRE(File);
        File << core::ToCanonicalJsonText(Timeline);
    }

private:
    [[nodiscard]] static f64 Rounded(f64 Value) {
        return std::round(Value * 100.0) / 100.0;
    }

    [[nodiscard]] static f64 FootAboveGroundCm(const ThirdPersonSampleSession& Session, asset::HumanoidBoneId Foot) {
        const std::optional<core::WorldPosition64> Position = Session.BoneWorldPosition(Foot);
        if (!Position.has_value()) {
            return 0.0;
        }
        const std::optional<f64> GroundY = Session.GroundHeightBelow(*Position);
        return GroundY.has_value() ? Rounded(100.0 * (Position->Y - *GroundY)) : 0.0;
    }

    core::Json Segments = core::Json::MakeArray();
    core::Json Frames = core::Json::MakeArray();
    std::map<std::string, std::string> AnimationNames;
    glm::dvec3 PreviousHipsOffsetM{0.0};
    bool HasPrevious = false;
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
            while (Timeline.FrameCount() < Recorder.GetFramesWritten()) {
                Timeline.AddFrame(Session);
            }
            Camera.Follow(false);
        });
    }
    ~ReviewRun() {
        Session.Engine.UnregisterFrameBoundaryHook(HookId);
    }
    ReviewRun(const ReviewRun&) = delete;
    ReviewRun& operator=(const ReviewRun&) = delete;

    // Scenarios: the motion quality scenarios (TestMotionQuality.cpp) this one plays, for the page's worst moments.
    void Start(const glm::dvec3& Position, f32 YawDeg, std::vector<std::string> Scenarios) {
        (void)Recorder.CaptureNewFrames();
        Recorder.SetPaused(true);
        StartScenario(Session, Position, YawDeg);
        (void)Recorder.CaptureNewFrames();
        Camera.Follow(true);
        Recorder.SetPaused(false);
        Timeline.BeginSegment(std::move(Scenarios), static_cast<usize>(Recorder.GetFramesWritten()));
    }

    // Starts a new timeline segment at the next saved frame without moving the player: Scenarios' ticks count from
    // here.
    void Mark(std::vector<std::string> Scenarios) {
        Timeline.BeginSegment(std::move(Scenarios), static_cast<usize>(Recorder.GetFramesWritten()));
    }

    [[nodiscard]] const MovieTimeline& GetTimeline() const {
        return Timeline;
    }

    void Hold(const StickHold& Input) {
        Session.StepWithStick(Input.Ticks, Input.MoveAxis, Input.Sprint, Input.Jump);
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
    MovieTimeline Timeline;
    u64 HookId = 0;
};

// The moves of TestMotionQuality.cpp (MeasureGait walk, MeasureTurn walk_turn90 and sprint_turn180, MeasureStairs
// stairs_up_walk, MeasureSlope slope20_up_walk) with the same inputs, about 21 s in all.
void PlayScenarios(ReviewRun& Run) {
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f, {"walk_start", "walk", "walk_stop"});
    Run.Hold({.Ticks = 60, .MoveAxis = StickForward});
    Run.Hold({.Ticks = 180, .MoveAxis = StickForward});
    Run.Hold({.Ticks = 120});

    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM - 10.0}, 0.0f, {"walk_turn90"});
    Run.Hold({.Ticks = 90, .MoveAxis = StickForward});
    Run.Hold({.Ticks = 120, .MoveAxis = StickRight});

    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM - 10.0}, 0.0f, {"sprint_turn180"});
    Run.Hold({.Ticks = 90, .MoveAxis = StickForward, .Sprint = true});
    Run.Hold({.Ticks = 120, .MoveAxis = StickBack, .Sprint = true});

    // The jumps of TestMotionQuality.cpp (MeasureJumps), each after half a second of standing so the pose it leaves
    // from shows; the standing and the walking jump share one shot.
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f, {});
    Run.Hold({.Ticks = 30});
    Run.Mark({"jump_stand"});
    Run.Hold({.Ticks = 150, .Jump = true});
    Run.Hold({.Ticks = 30});
    Run.Hold({.Ticks = 120, .MoveAxis = StickForward});
    Run.Mark({"jump_walk"});
    Run.Hold({.Ticks = 150, .MoveAxis = StickForward, .Jump = true});
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f, {});
    Run.Hold({.Ticks = 30});
    Run.Hold({.Ticks = 120, .MoveAxis = StickForward, .Sprint = true});
    Run.Mark({"jump_sprint"});
    Run.Hold({.Ticks = 150, .MoveAxis = StickForward, .Sprint = true, .Jump = true});

    Run.Start(glm::dvec3{StairsXM, 0.05, -1.0}, 0.0f, {"stairs_up_walk"});
    Run.HoldUntilZ({.MoveAxis = StickForward}, -7.0, false, 600);

    Run.Start(glm::dvec3{SlopeXM, 0.05, -6.0}, 0.0f, {"slope20_up_walk"});
    Run.HoldUntilZ({.MoveAxis = StickForward}, SlopeTopZM - 0.5, false, 600);
}

void RecordVariant(const std::filesystem::path& Directory, const test::MotionVariant& Variant) {
    ThirdPersonSampleSession Session(true, MovieWidth, MovieHeight, true);
    if (!Session.Initialized || !Session.Engine.IsGraphicsActive()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the motion review movies");
    }
    REQUIRE(Session.Player.IsValid());
    if (std::string Error; !test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, Error)) {
        FAIL(Error);
    }
    // Review movies show the locomotion debug lines (input, predicted and playing paths, pinned feet).
    REQUIRE(Session.Engine.PatchTuning("debug_draw", core::Json{{"locomotion", true}}));
    Session.Step(10);

    std::error_code RemoveError;
    std::filesystem::remove_all(Directory, RemoveError);
    cli::MovieRecorder Recorder;
    REQUIRE(Recorder.Start(Session.Engine, Directory));
    {
        ReviewRun Run(Session, Recorder);
        PlayScenarios(Run);
        (void)Recorder.CaptureNewFrames();
        std::filesystem::path TimelinePath = Directory;
        TimelinePath.replace_extension(".timeline.json");
        Run.GetTimeline().Write(TimelinePath);
    }
    const cli::MovieWriteResult Result = Recorder.Finish();
    INFO(Result.ErrorMessage);
    REQUIRE(Result.Ok);
    REQUIRE(Result.FramesWritten > 600u);
}

// The scene with only its player's animation graph changed.
[[nodiscard]] test::MotionVariant GraphVariant(std::string_view Id, std::string_view Graph) {
    core::Json GraphPlayer = core::Json::MakeObject();
    GraphPlayer["graph"] = std::string(Graph);
    core::Json Components = core::Json::MakeObject();
    Components["AnimationGraphPlayer"] = std::move(GraphPlayer);
    return {.Id = std::string(Id), .Title = std::string(Id), .PlayerComponents = std::move(Components)};
}

// The movie's folder is Id, the name .github/workflows/ci.yml encodes it by.
void RecordGraph(const std::filesystem::path& MovieRoot, std::string_view Id, std::string_view Graph) {
    RecordVariant(MovieRoot / std::string(Id), GraphVariant(Id, Graph));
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
    RecordGraph(MovieRoot / "motion", "default", test::BlendSpaceGraph);
}

TEST_CASE(
    "Third Person Sample: motion review movie, motion matching",
    "[game_project][third_person_sample][anim][review_movie]"
) {
    const std::filesystem::path MovieRoot = ReviewMovieRoot();
    if (MovieRoot.empty()) {
        SKIP("Review movies are rendered only when PLANA_REVIEW_MOVIE_DIR collects them");
    }
    RecordGraph(MovieRoot / "motion", "motion_matching", test::BasicMotionMatchingGraph);
}

TEST_CASE(
    "Third Person Sample: motion review movie, hybrid",
    "[game_project][third_person_sample][anim][review_movie]"
) {
    const std::filesystem::path MovieRoot = ReviewMovieRoot();
    if (MovieRoot.empty()) {
        SKIP("Review movies are rendered only when PLANA_REVIEW_MOVIE_DIR collects them");
    }
    RecordGraph(MovieRoot / "motion", "hybrid_o3de", test::HybridGraph);
}

TEST_CASE(
    "Third Person Sample: review movies of the variants in PLANA_MOTION_VARIANTS_DIR",
    "[game_project][third_person_sample][anim][review_movie][motion_variants]"
) {
    const std::string VariantDirectory = platform::ReadEnvironmentVariable("PLANA_MOTION_VARIANTS_DIR");
    const std::string ResultDirectory = platform::ReadEnvironmentVariable("PLANA_MOTION_RESULT_DIR");
    if (VariantDirectory.empty() || ResultDirectory.empty()) {
        SKIP("set PLANA_MOTION_VARIANTS_DIR and PLANA_MOTION_RESULT_DIR to record the variants' review movies");
    }
    const std::vector<std::filesystem::path> Paths = test::ListMotionVariantFiles(VariantDirectory);
    REQUIRE_FALSE(Paths.empty());
    REQUIRE(Paths.size() <= test::MaxMotionVariantsPerRun);
    std::vector<test::MotionVariant> Variants;
    for (const std::filesystem::path& Path : Paths) {
        std::string Error;
        std::optional<test::MotionVariant> Variant = test::ReadMotionVariantFile(Path, Error);
        if (!Variant) {
            FAIL(Error);
            return;
        }
        Variants.push_back(std::move(*Variant));
    }
    for (const test::MotionVariant& Variant : Variants) {
        INFO(Variant.Id);
        RecordVariant(std::filesystem::path{ResultDirectory} / (Variant.Id + ".movie"), Variant);
    }
}

#endif
