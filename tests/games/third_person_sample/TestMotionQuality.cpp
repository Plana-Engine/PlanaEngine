// Motion quality of the Third Person Sample player, measured on the CPU with no window: the player is driven with
// stick input like a person plays it (idle, walk, sprint, start, stop, turns, stairs, slopes) and every tick its
// bones are read after animation and IK. Every scenario starts its animation over; the flat ones run once per start
// time in StartStandTicks and report the mean. The numbers (foot slide, feet in or above the ground, joint jerk,
// response times, knee/foot/palm directions and left/right symmetry) of each committed locomotion variant
// (tests/games/third_person_sample/motion_variants/<id>.variant.json: player component fields, tuning patches) are
// compared with its <id>.baseline.json: a number worse than its baseline by more than the tolerance fails the test.
// Every run prints the whole table (and adds it to the GitHub job summary in CI), so a pull request shows the numbers
// before and after its change. An intended change records new baselines: run the test with
// PLANA_UPDATE_MOTION_BASELINE=1 and commit the files. Every largest-value number also names its worst moment: the
// scenario time, the start time it happened in and the animation playing then (the clip motion matching chose, or the
// heaviest blend space clip). With PLANA_MOTION_RESULT_DIR set, each variant also writes its numbers and worst moments
// to <dir>/<variant id>.metrics.json for scripts to compare runs; PLANA_MOTION_VARIANTS_DIR measures experimental
// variants from another folder the same way.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "MotionVariant.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "ThirdPersonMotionScenarios.h"
#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/platform/Process.h"

#if defined(PLANA_TEST_CONTENT_DIR) && defined(PLANA_TEST_MOTION_VARIANT_DIR)

namespace {

using namespace plana;
using test::ThirdPersonSampleSession;
using Bone = asset::HumanoidBoneId;
using namespace test::motion_scenarios;

constexpr f64 TickSec = 1.0 / 60.0;
// A foot whose ball is within this height of where it rests, moving up or down slower than ContactVerticalMps and along
// the ground slower than ContactPlanarMps, is on the ground; a contact shorter than MinContactTicks is a touch, not a
// step. Captured walks swing the foot past the other a centimeter or two above the floor at 3 to 5 m/s: that is a
// swing, not a slide.
constexpr f64 ContactHeightM = 0.025;
constexpr f64 ContactVerticalMps = 0.8;
constexpr f64 ContactPlanarMps = 2.5;
constexpr i32 MinContactTicks = 3;
// A knee bent less than this away from the hip-ankle line points nowhere in particular: its direction is not measured.
constexpr f64 MinKneeBendM = 0.02;
// A foot shorter than this seen from above (pointing at the ground) has no direction worth measuring.
constexpr f64 MinFootLengthM = 0.04;
// Nor has a foot pitched steeper than about 45 degrees (pushing off on its toes, seen from above less than this share
// of its length): its heading flips as it passes upright, which is no twist of the leg.
constexpr f64 MinFootFlatShare = 0.7;
// The body faces the new way once the pelvis is within this angle of it.
constexpr f64 FacingToleranceDeg = 15.0;
constexpr f64 StoppedSpeedMps = 0.05;

constexpr std::array<std::string_view, 2> SideNames = {"left", "right"};

[[nodiscard]] glm::dvec3 ToVector(const core::WorldPosition64& Position) {
    return {Position.X, Position.Y, Position.Z};
}

[[nodiscard]] glm::dvec3 Flat(const glm::dvec3& Vector) {
    return {Vector.x, 0.0, Vector.z};
}

// Angle in degrees from A to B seen from above, positive for a left turn (-Z toward -X, counterclockwise from above).
[[nodiscard]] f64 SignedYawDeg(const glm::dvec3& A, const glm::dvec3& B) {
    const f64 Cross = A.z * B.x - A.x * B.z;
    return glm::degrees(std::atan2(Cross, A.x * B.x + A.z * B.z));
}

[[nodiscard]] f64 AngleBetweenDeg(const glm::dvec3& A, const glm::dvec3& B) {
    const f64 Lengths = glm::length(A) * glm::length(B);
    if (Lengths <= 0.0) {
        return 0.0;
    }
    return glm::degrees(std::acos(std::clamp(glm::dot(A, B) / Lengths, -1.0, 1.0)));
}

struct LegPoints {
    glm::dvec3 UpperLeg{0.0};
    glm::dvec3 Knee{0.0};
    glm::dvec3 Ankle{0.0};
    glm::dvec3 Toes{0.0};
    // Heights above the ground right under the ankle (the higher of the ground under ankle and toes, as a foot rests
    // on the highest ground under it) and under the toes.
    f64 AnkleAboveGroundM = 0.0;
    f64 ToesAboveGroundM = 0.0;
};

struct PalmPoints {
    glm::dvec3 Hand{0.0};
    glm::dvec3 IndexProximal{0.0};
    glm::dvec3 MiddleProximal{0.0};
    glm::dvec3 LittleProximal{0.0};
};

// The player's bones in world space after animation and IK, one tick.
struct BodyFrame {
    glm::dvec3 Hips{0.0};
    glm::dvec3 Head{0.0};
    std::array<glm::dvec3, 2> Hands{};
    std::array<LegPoints, 2> Legs{};
    std::array<std::optional<PalmPoints>, 2> Palms{};
    glm::dvec3 CapsuleVelocityMps{0.0};
    // Where the character's capsule (its Transform) stands.
    glm::dvec3 CapsuleM{0.0};
    bool Grounded = false;
    // The animation playing: "<state>: <clip>" (DescribeAnimation).
    std::string Animation;
    // Trace column (PLANA_MOTION_JUMP_TRACE): the motion matching search state of this tick, empty while off.
    std::string Search;

    // Pelvis facing seen from above, from the line between the hip joints (the left hip is on the -X side of a body
    // facing -Z).
    [[nodiscard]] glm::dvec3 PelvisForward() const {
        const glm::dvec3 ToLeft = Flat(Legs[0].UpperLeg - Legs[1].UpperLeg);
        return glm::normalize(glm::cross(ToLeft, glm::dvec3{0.0, 1.0, 0.0}));
    }

    [[nodiscard]] f64 CapsuleSpeedMps() const {
        return glm::length(Flat(CapsuleVelocityMps));
    }
};

[[nodiscard]] glm::dvec3 RequireBone(const ThirdPersonSampleSession& Session, Bone Id) {
    const std::optional<core::WorldPosition64> Position = Session.BoneWorldPosition(Id);
    if (!Position.has_value()) {
        FAIL_CHECK("the avatar maps no " << asset::HumanoidBoneIdToPascalName(Id) << " bone");
        return glm::dvec3{0.0};
    }
    return ToVector(*Position);
}

[[nodiscard]] f64 GroundBelow(const ThirdPersonSampleSession& Session, const glm::dvec3& Position) {
    const std::optional<f64> GroundY =
        Session.GroundHeightBelow(core::WorldPosition64{Position.x, Position.y, Position.z});
    if (!GroundY.has_value()) {
        FAIL_CHECK("no ground under " << Position.x << ", " << Position.z);
        return 0.0;
    }
    return *GroundY;
}

[[nodiscard]] LegPoints ReadLeg(const ThirdPersonSampleSession& Session, std::array<Bone, 4> Bones) {
    LegPoints Leg;
    Leg.UpperLeg = RequireBone(Session, Bones[0]);
    Leg.Knee = RequireBone(Session, Bones[1]);
    Leg.Ankle = RequireBone(Session, Bones[2]);
    Leg.Toes = RequireBone(Session, Bones[3]);
    const f64 ToesGroundM = GroundBelow(Session, Leg.Toes);
    Leg.AnkleAboveGroundM = Leg.Ankle.y - std::max(GroundBelow(Session, Leg.Ankle), ToesGroundM);
    Leg.ToesAboveGroundM = Leg.Toes.y - ToesGroundM;
    return Leg;
}

[[nodiscard]] std::optional<PalmPoints> ReadPalm(const ThirdPersonSampleSession& Session, std::array<Bone, 4> Bones) {
    std::array<glm::dvec3, 4> Positions{};
    for (usize Index = 0; Index < Bones.size(); ++Index) {
        const std::optional<core::WorldPosition64> Position = Session.BoneWorldPosition(Bones[Index]);
        if (!Position.has_value()) {
            return std::nullopt;
        }
        Positions[Index] = ToVector(*Position);
    }
    return PalmPoints{
        .Hand = Positions[0],
        .IndexProximal = Positions[1],
        .MiddleProximal = Positions[2],
        .LittleProximal = Positions[3],
    };
}

[[nodiscard]] BodyFrame ReadBody(const ThirdPersonSampleSession& Session, std::map<std::string, std::string>& Names) {
    BodyFrame Body;
    Body.Hips = RequireBone(Session, Bone::Hips);
    Body.Head = RequireBone(Session, Bone::Head);
    Body.Hands = {RequireBone(Session, Bone::LeftHand), RequireBone(Session, Bone::RightHand)};
    Body.Legs = {
        ReadLeg(Session, {Bone::LeftUpperLeg, Bone::LeftLowerLeg, Bone::LeftFoot, Bone::LeftToes}),
        ReadLeg(Session, {Bone::RightUpperLeg, Bone::RightLowerLeg, Bone::RightFoot, Bone::RightToes}),
    };
    Body.Palms = {
        ReadPalm(
            Session,
            {Bone::LeftHand, Bone::LeftIndexProximal, Bone::LeftMiddleProximal, Bone::LeftLittleProximal}
        ),
        ReadPalm(
            Session,
            {Bone::RightHand, Bone::RightIndexProximal, Bone::RightMiddleProximal, Bone::RightLittleProximal}
        ),
    };
    const physics::CharacterControllerRuntimeComponent& Character = Session.PlayerCharacter();
    Body.CapsuleVelocityMps = glm::dvec3{Character.VelocityMps};
    const core::WorldPosition64& Capsule = Session.PlayerTransform().Position;
    Body.CapsuleM = glm::dvec3{Capsule.X, Capsule.Y, Capsule.Z};
    Body.Grounded = Character.IsGrounded;
    Body.Animation = DescribeAnimation(Session, Names);
    if (const auto* Run = Session.Engine.GetWorld().TryGet<anim::AnimatorRuntimeComponent>(Session.Player);
        Run != nullptr && Run->MotionMatching.Active) {
        const anim::MotionMatchingState& Motion = Run->MotionMatching;
        const auto Parts = [](const anim::MotionCostBreakdown& Cost) {
            return std::format(
                "{:.2f};{:.2f};{:.2f};{:.2f};{:.2f};{:.2f};{:.2f};{:.2f};{:.2f}",
                Cost.Total(),
                Cost.FootPosition,
                Cost.FootVelocity,
                Cost.HipsVelocity,
                Cost.TrajectoryPosition,
                Cost.TrajectoryDirection,
                Cost.PastTrajectoryPosition,
                Cost.PastTrajectoryDirection,
                Cost.GaitMismatch
            );
        };
        Body.Search = std::format(
            "{};{:.3f};{};{};{};{:.3f};{}",
            Motion.ClipIndex,
            Motion.ClipTimeSec,
            Motion.JumpPending ? 1 : 0,
            Parts(Motion.CurrentBreakdown),
            Parts(Motion.BestBreakdown),
            Motion.SinceSearchSec,
            Motion.JumpCount
        );
    }
    return Body;
}

// Palm normal pointing out of the palm. In a T-pose the left fingers point -X with the index finger in front (-Z),
// so (fingers x index-to-little) points down out of the palm; the right hand is the mirror image, so the order flips.
[[nodiscard]] glm::dvec3 PalmNormal(const PalmPoints& Palm, usize Side) {
    const glm::dvec3 Fingers = Palm.MiddleProximal - Palm.Hand;
    const glm::dvec3 Across = Palm.IndexProximal - Palm.LittleProximal;
    return Side == 0 ? glm::cross(Fingers, Across) : glm::cross(Across, Fingers);
}

// How far each foot rests above the ground (ankle and toes) while standing still on flat ground; foot heights in
// every scenario are measured from these.
struct RestHeights {
    std::array<f64, 2> AnkleM{};
    std::array<f64, 2> ToesM{};
};

// Height of a foot's lowest point (ankle or ball) above where it rests, and how deep it is below that.
struct FootContact {
    f64 HeightM = 0.0;
    f64 SinkM = 0.0;
};

[[nodiscard]] FootContact MeasureFoot(const LegPoints& Leg, const RestHeights& Rest, usize Side) {
    const f64 AnkleM = Leg.AnkleAboveGroundM - Rest.AnkleM[Side];
    const f64 ToesM = Leg.ToesAboveGroundM - Rest.ToesM[Side];
    FootContact Contact;
    Contact.HeightM = std::min(AnkleM, ToesM);
    Contact.SinkM = std::max(0.0, -Contact.HeightM);
    return Contact;
}

// When a largest-value number happened: the tick from the scenario's start (after standing), the extra standing ticks
// of the run it happened in, and the animation playing then.
struct WorstMoment {
    f64 Value = 0.0;
    i32 StartStandTicks = 0;
    usize Tick = 0;
    std::string Animation;
};

// One setup's numbers ("<scenario>.<name>_<unit>") and the worst moment of each largest-value number.
struct MotionResults {
    std::map<std::string, f64> Values;
    std::map<std::string, WorstMoment> Worst;
};

// What a scenario measures beyond the common numbers.
struct ScenarioOptions {
    // Both feet leave the ground in a running stride, so a floating support foot is only measured without flight.
    bool MeasureFloat = true;
    // Palms and left/right symmetry are measured standing still.
    bool MeasureStandingPose = false;
};

// Accumulates the per-tick numbers of one scenario.
class MotionMeasure final {
public:
    MotionMeasure(const RestHeights& FootRest, ScenarioOptions MeasureOptions)
        : Rest(FootRest)
        , Options(MeasureOptions) {}

    void Add(const BodyFrame& Body, usize Tick) {
        Now = {.Tick = Tick, .Animation = Body.Animation};
        AddFeet(Body);
        AddJerk(Body);
        AddOrientation(Body);
        // How far the hips moved against the capsule in one tick: a snap of the shown body (a teleport) is a spike.
        const glm::dvec3 HipsOffsetM = Body.Hips - Body.CapsuleM;
        if (Ticks > 0) {
            RaiseMax(MaxBodyPopM, glm::length(HipsOffsetM - PreviousHipsOffsetM), "body_pop_max_cm");
        }
        PreviousHipsOffsetM = HipsOffsetM;
        ++Ticks;
    }

    // Writes the scenario's numbers as "<Scenario>.<name>_<unit>", and the worst moment of each largest-value one.
    void Report(std::string_view Scenario, MotionResults& Results, i32 StartStandTicks = 0) {
        const auto Put = [&](std::string_view Name, f64 Value) {
            const std::string Key = std::format("{}.{}", Scenario, Name);
            Results.Values[Key] = Value;
            if (const auto Found = Worst.find(std::string(Name)); Found != Worst.end()) {
                WorstMoment Moment = Found->second;
                Moment.Value = Value;
                Moment.StartStandTicks = StartStandTicks;
                Results.Worst[Key] = std::move(Moment);
            }
        };
        for (usize Side = 0; Side < 2; ++Side) {
            EndContact(Side);
        }
        f64 SlideSumM = 0.0;
        f64 SlideMaxM = 0.0;
        for (const StepSlide& Step : StepSlides) {
            SlideSumM += Step.SlideM;
            if (Step.SlideM > SlideMaxM) {
                SlideMaxM = Step.SlideM;
                Worst["foot_slide_max_step_cm"] = Step.Start;
            }
        }
        const f64 SlideMeanM = StepSlides.empty() ? 0.0 : SlideSumM / static_cast<f64>(StepSlides.size());
        Put("foot_slide_per_step_cm", SlideMeanM * 100.0);
        Put("foot_slide_max_step_cm", SlideMaxM * 100.0);
        Put("foot_sink_max_cm", MaxSinkM * 100.0);
        if (Options.MeasureFloat) {
            Put("support_foot_float_max_cm", MaxFloatM * 100.0);
        }
        const f64 JerkRms = JerkSamples > 0 ? std::sqrt(JerkSquaredSum / static_cast<f64>(JerkSamples)) : 0.0;
        Put("jerk_rms_mps3", JerkRms);
        Put("jerk_max_mps3", MaxJerk);
        Put("body_pop_max_cm", MaxBodyPopM * 100.0);
        Put("knee_off_toe_direction_max_deg", MaxKneeOffToeDeg);
        Put("toe_out_max_deg", MaxToeOutDeg);
        if (Options.MeasureStandingPose && Ticks > 0) {
            const f64 Count = static_cast<f64>(Ticks);
            for (usize Side = 0; Side < 2; ++Side) {
                Put(std::format("{}_toe_out_deg", SideNames[Side]), std::abs(ToeOutSumDeg[Side] / Count));
                Put(std::format("{}_ankle_above_rest_cm", SideNames[Side]), std::abs(HeightSumM[Side] / Count) * 100.0);
            }
            Put("toe_out_left_right_difference_deg", std::abs(ToeOutSumDeg[0] - ToeOutSumDeg[1]) / Count);
            if (PalmTicks > 0) {
                const f64 PalmCount = static_cast<f64>(PalmTicks);
                for (usize Side = 0; Side < 2; ++Side) {
                    Put(std::format("{}_palm_off_thigh_deg", SideNames[Side]), PalmSumDeg[Side] / PalmCount);
                }
                Put("palm_left_right_difference_deg", std::abs(PalmSumDeg[0] - PalmSumDeg[1]) / PalmCount);
            }
        }
    }

private:
    struct ContactSpan {
        bool Active = false;
        i32 Ticks = 0;
        f64 SlideM = 0.0;
        // The tick the foot touched down.
        WorstMoment Start;
    };

    struct StepSlide {
        f64 SlideM = 0.0;
        WorstMoment Start;
    };

    // Raises Max to Value, remembering this tick as the worst moment of Metric.
    void RaiseMax(f64& Max, f64 Value, std::string_view Metric) {
        if (Value > Max) {
            Max = Value;
            Worst[std::string(Metric)] = Now;
        }
    }

    // Foot slide follows the definition the animation work has used on the PC: a foot is in contact while its ball
    // (toes joint) is within ContactHeightM of where it rests and moves up or down slower than ContactVerticalMps
    // (and along the ground slower than ContactPlanarMps);
    // each tick of contact slides by the smaller of the ankle's and the ball's ground travel (a heel or toe pivot is
    // not a slide); a step is a contact of at least MinContactTicks ticks, and its slide is the sum over its ticks.
    void AddFeet(const BodyFrame& Body) {
        f64 LowestM = 1.0e9;
        for (usize Side = 0; Side < 2; ++Side) {
            const LegPoints& Leg = Body.Legs[Side];
            const FootContact Foot = MeasureFoot(Leg, Rest, Side);
            RaiseMax(MaxSinkM, Foot.SinkM, "foot_sink_max_cm");
            LowestM = std::min(LowestM, Foot.HeightM);
            HeightSumM[Side] += Foot.HeightM;
            if (Ticks == 0) {
                continue;
            }
            const LegPoints& Previous = PreviousLegs[Side];
            const f64 BallVerticalMps = std::abs(Leg.Toes.y - Previous.Toes.y) / TickSec;
            const f64 BallAboveRestM = Leg.ToesAboveGroundM - Rest.ToesM[Side];
            const f64 BallPlanarMps = glm::length(Flat(Leg.Toes - Previous.Toes)) / TickSec;
            if (BallAboveRestM > ContactHeightM || BallVerticalMps >= ContactVerticalMps ||
                BallPlanarMps >= ContactPlanarMps) {
                EndContact(Side);
                continue;
            }
            ContactSpan& Span = Contacts[Side];
            if (!Span.Active) {
                Span.Start = Now;
            }
            Span.Active = true;
            ++Span.Ticks;
            Span.SlideM +=
                std::min(glm::length(Flat(Leg.Ankle - Previous.Ankle)), glm::length(Flat(Leg.Toes - Previous.Toes)));
        }
        if (Body.Grounded) {
            RaiseMax(MaxFloatM, LowestM, "support_foot_float_max_cm");
        }
        PreviousLegs = Body.Legs;
    }

    void EndContact(usize Side) {
        ContactSpan& Span = Contacts[Side];
        if (Span.Active && Span.Ticks >= MinContactTicks) {
            StepSlides.push_back({.SlideM = Span.SlideM, .Start = Span.Start});
        }
        Span = ContactSpan{};
    }

    // Jerk (third derivative of position) of the hips, head, hands and feet in world space: pops and shakes.
    void AddJerk(const BodyFrame& Body) {
        const std::array<glm::dvec3, 6> Points = {
            Body.Hips,
            Body.Head,
            Body.Hands[0],
            Body.Hands[1],
            Body.Legs[0].Ankle,
            Body.Legs[1].Ankle,
        };
        History[0] = History[1];
        History[1] = History[2];
        History[2] = History[3];
        History[3] = Points;
        if (Ticks < 3) {
            return;
        }
        const f64 TickCubedSec = TickSec * TickSec * TickSec;
        for (usize Joint = 0; Joint < Points.size(); ++Joint) {
            const glm::dvec3 Difference =
                History[3][Joint] - 3.0 * History[2][Joint] + 3.0 * History[1][Joint] - History[0][Joint];
            const f64 Jerk = glm::length(Difference) / TickCubedSec;
            JerkSquaredSum += Jerk * Jerk;
            RaiseMax(MaxJerk, Jerk, "jerk_max_mps3");
            ++JerkSamples;
        }
    }

    // Knees of planted feet bend toward the toes, planted feet point roughly where the pelvis faces, and palms face the
    // thighs.
    void AddOrientation(const BodyFrame& Body) {
        const glm::dvec3 Forward = Body.PelvisForward();
        for (usize Side = 0; Side < 2; ++Side) {
            const LegPoints& Leg = Body.Legs[Side];
            const glm::dvec3 FootForward = Flat(Leg.Toes - Leg.Ankle);
            if (glm::length(FootForward) < MinFootLengthM ||
                glm::length(FootForward) < MinFootFlatShare * glm::length(Leg.Toes - Leg.Ankle)) {
                continue;
            }
            const glm::dvec3 HipToAnkle = Leg.Ankle - Leg.UpperLeg;
            const f64 Along = glm::dot(Leg.Knee - Leg.UpperLeg, HipToAnkle) / glm::dot(HipToAnkle, HipToAnkle);
            const glm::dvec3 KneeBend = Flat(Leg.Knee - (Leg.UpperLeg + Along * HipToAnkle));
            // Only on the ground: a swinging leg kicked back points its toes backward behind a forward knee.
            if (Contacts[Side].Active && glm::length(KneeBend) >= MinKneeBendM) {
                RaiseMax(MaxKneeOffToeDeg, AngleBetweenDeg(KneeBend, FootForward), "knee_off_toe_direction_max_deg");
            }
            // Toe-out turns the left foot toward its outside (-X when facing -Z) and the right foot toward +X.
            const f64 YawDeg = SignedYawDeg(Forward, FootForward);
            const f64 ToeOutDeg = Side == 0 ? YawDeg : -YawDeg;
            ToeOutSumDeg[Side] += ToeOutDeg;
            if (Contacts[Side].Active) {
                RaiseMax(MaxToeOutDeg, std::abs(ToeOutDeg), "toe_out_max_deg");
            }
        }
        const std::optional<PalmPoints>& LeftPalm = Body.Palms[0];
        const std::optional<PalmPoints>& RightPalm = Body.Palms[1];
        if (LeftPalm.has_value() && RightPalm.has_value()) {
            const glm::dvec3 ToLeft = glm::cross(glm::dvec3{0.0, 1.0, 0.0}, Forward);
            PalmSumDeg[0] += AngleBetweenDeg(PalmNormal(*LeftPalm, 0), -ToLeft);
            PalmSumDeg[1] += AngleBetweenDeg(PalmNormal(*RightPalm, 1), ToLeft);
            ++PalmTicks;
        }
    }

    RestHeights Rest;
    ScenarioOptions Options;
    i32 Ticks = 0;
    std::array<ContactSpan, 2> Contacts{};
    std::array<LegPoints, 2> PreviousLegs{};
    std::vector<StepSlide> StepSlides;
    // This tick (Add), and the worst moment of each largest-value number by its name without the scenario.
    WorstMoment Now;
    std::map<std::string, WorstMoment> Worst;
    f64 MaxSinkM = 0.0;
    f64 MaxFloatM = 0.0;
    f64 MaxBodyPopM = 0.0;
    glm::dvec3 PreviousHipsOffsetM{0.0};
    std::array<std::array<glm::dvec3, 6>, 4> History{};
    f64 JerkSquaredSum = 0.0;
    f64 MaxJerk = 0.0;
    i32 JerkSamples = 0;
    f64 MaxKneeOffToeDeg = 0.0;
    f64 MaxToeOutDeg = 0.0;
    std::array<f64, 2> ToeOutSumDeg{};
    std::array<f64, 2> HeightSumM{};
    std::array<f64, 2> PalmSumDeg{};
    i32 PalmTicks = 0;
};

// Extra standing ticks before each flat scenario starts, one measured run each; the numbers are their means. Motion
// matching picks its clips from the pose it stands in, so a single start time measures one path of clips by chance.
constexpr std::array<i32, 3> StartStandTicks{0, 10, 20};

// Drives the sample through one scenario and keeps every tick's body.
class ScenarioRun final {
public:
    explicit ScenarioRun(ThirdPersonSampleSession& Sample, i32 InStandTicks = 0)
        : Session(Sample)
        , StandTicks(InStandTicks) {}

    // Puts the player at Position facing YawDeg with the camera behind it, and lets it stand still for a second plus
    // StandTicks. The animation starts over, so no scenario depends on the clips the one before it ended in.
    void Start(const glm::dvec3& Position, f32 YawDeg) {
        auto* Runtime =
            Session.Engine.GetWorld().TryGet<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Session.Player);
        REQUIRE(Runtime != nullptr);
        *Runtime = anim::AnimatorRuntimeComponent{};
        StartScenario(Session, Position, YawDeg);
        if (StandTicks > 0) {
            Session.Step(StandTicks);
        }
        Bodies.clear();
        Bodies.push_back(ReadBody(Session, AnimationNames));
    }

    // Holds the stick; returns the index of the first body recorded under this input.
    usize Hold(const StickHold& Input) {
        const usize First = Bodies.size();
        for (i32 Tick = 0; Tick < Input.Ticks; ++Tick) {
            Session.StepWithStick(1, Input.MoveAxis, Input.Sprint, Input.Jump && Tick == 0);
            Bodies.push_back(ReadBody(Session, AnimationNames));
        }
        return First;
    }

    // Holds the stick until the player reaches TargetZM (going +Z when Increasing, else -Z), at most MaxTicks.
    void HoldUntilZ(const StickHold& Input, f64 TargetZM, bool Increasing, i32 MaxTicks) {
        for (i32 Tick = 0; Tick < MaxTicks; ++Tick) {
            const f64 ZM = Session.PlayerTransform().Position.Z;
            if (Increasing ? ZM >= TargetZM : ZM <= TargetZM) {
                return;
            }
            Session.StepWithStick(1, Input.MoveAxis, Input.Sprint);
            Bodies.push_back(ReadBody(Session, AnimationNames));
        }
        FAIL(std::format("the player did not reach z = {} m in {} ticks", TargetZM, MaxTicks));
    }

    // Measures the bodies from index First on.
    [[nodiscard]] MotionMeasure Measure(usize First, const RestHeights& Rest, ScenarioOptions Options) const {
        MotionMeasure Result(Rest, Options);
        for (usize Index = First; Index < Bodies.size(); ++Index) {
            Result.Add(Bodies[Index], Index);
        }
        return Result;
    }

    std::vector<BodyFrame> Bodies;

private:
    ThirdPersonSampleSession& Session;
    std::map<std::string, std::string> AnimationNames;
    i32 StandTicks = 0;
};

// Time in seconds from body First until the capsule first reaches 90 % of its speed at the end of the run.
[[nodiscard]] f64 TimeToSpeedSec(const std::vector<BodyFrame>& Bodies, usize First) {
    const f64 TargetMps = Bodies.back().CapsuleSpeedMps() * 0.9;
    for (usize Index = First; Index < Bodies.size(); ++Index) {
        if (Bodies[Index].CapsuleSpeedMps() >= TargetMps) {
            return static_cast<f64>(Index - First + 1) * TickSec;
        }
    }
    FAIL_CHECK("the capsule never reached its final speed");
    return 0.0;
}

// Time in seconds from body First until the capsule stops.
[[nodiscard]] f64 TimeToStopSec(const std::vector<BodyFrame>& Bodies, usize First) {
    for (usize Index = First; Index < Bodies.size(); ++Index) {
        if (Bodies[Index].CapsuleSpeedMps() < StoppedSpeedMps) {
            return static_cast<f64>(Index - First + 1) * TickSec;
        }
    }
    FAIL_CHECK("the capsule did not stop");
    return 0.0;
}

// Time in seconds from body First until the pelvis faces where the capsule moves at the end of the run (within 15
// degrees).
[[nodiscard]] f64 TimeToFaceSec(const std::vector<BodyFrame>& Bodies, usize First) {
    const glm::dvec3 Target = Flat(Bodies.back().CapsuleVelocityMps);
    REQUIRE(glm::length(Target) > 0.5);
    for (usize Index = First; Index < Bodies.size(); ++Index) {
        if (AngleBetweenDeg(Bodies[Index].PelvisForward(), Target) <= FacingToleranceDeg) {
            return static_cast<f64>(Index - First + 1) * TickSec;
        }
    }
    FAIL_CHECK("the body never faced the new direction");
    return 0.0;
}

// Time in seconds from body First until the body has settled: from then on both feet stay on the ground and the hips
// stop.
[[nodiscard]] f64 TimeToSettleSec(const std::vector<BodyFrame>& Bodies, usize First, const RestHeights& Rest) {
    usize Settled = Bodies.size();
    for (usize Index = Bodies.size() - 1; Index > First; --Index) {
        const BodyFrame& Body = Bodies[Index];
        const f64 HipsSpeedMps = glm::length(Flat(Body.Hips - Bodies[Index - 1].Hips)) / TickSec;
        bool FeetDown = true;
        for (usize Side = 0; Side < 2; ++Side) {
            FeetDown = FeetDown && MeasureFoot(Body.Legs[Side], Rest, Side).HeightM <= ContactHeightM;
        }
        if (!FeetDown || HipsSpeedMps >= StoppedSpeedMps) {
            break;
        }
        Settled = Index;
    }
    if (Settled >= Bodies.size()) {
        // Never settled within the run: the whole window after First.
        return static_cast<f64>(Bodies.size() - First) * TickSec;
    }
    return static_cast<f64>(Settled - First) * TickSec;
}

[[nodiscard]] RestHeights MeasureRestHeights(ThirdPersonSampleSession& Session) {
    ScenarioRun Run(Session);
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
    const BodyFrame& Body = Run.Bodies.back();
    RestHeights Rest;
    for (usize Side = 0; Side < 2; ++Side) {
        Rest.AnkleM[Side] = Body.Legs[Side].AnkleAboveGroundM;
        Rest.ToesM[Side] = Body.Legs[Side].ToesAboveGroundM;
    }
    return Rest;
}

void WriteJumpTrace(std::string_view Name, const std::vector<BodyFrame>& Bodies);

void MeasureIdle(ThirdPersonSampleSession& Session, const RestHeights& Rest, i32 StandTicks, MotionResults& Results) {
    ScenarioRun Run(Session, StandTicks);
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
    const usize First = Run.Hold({.Ticks = 180});
    Run.Measure(First, Rest, {.MeasureStandingPose = true}).Report("idle", Results, StandTicks);
}

// Starts from standing, holds the stick forward for 4 s and lets go for 2 s on the flat lane.
void MeasureGait(
    ThirdPersonSampleSession& Session,
    const RestHeights& Rest,
    std::string_view Name,
    bool Sprint,
    i32 StandTicks,
    MotionResults& Results
) {
    ScenarioRun Run(Session, StandTicks);
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
    const usize StartIndex = Run.Hold({.Ticks = 60, .MoveAxis = StickForward, .Sprint = Sprint});
    const usize SteadyIndex = Run.Hold({.Ticks = 180, .MoveAxis = StickForward, .Sprint = Sprint});
    Results.Values[std::format("{}.start_to_speed_sec", Name)] = TimeToSpeedSec(Run.Bodies, StartIndex);
    const ScenarioOptions Moving{.MeasureFloat = !Sprint};
    Run.Measure(SteadyIndex, Rest, Moving).Report(Name, Results, StandTicks);
    Run.Measure(StartIndex, Rest, Moving).Report(std::format("{}_start", Name), Results, StandTicks);

    const usize StopIndex = Run.Hold({.Ticks = 120});
    const std::string StopName = std::format("{}_stop", Name);
    Results.Values[StopName + ".capsule_stop_sec"] = TimeToStopSec(Run.Bodies, StopIndex);
    Results.Values[StopName + ".settle_sec"] = TimeToSettleSec(Run.Bodies, StopIndex, Rest);
    Run.Measure(StopIndex, Rest, {}).Report(StopName, Results, StandTicks);
    WriteJumpTrace(std::format("gait_{}_{}", Name, StandTicks), Run.Bodies);
}

// Moves forward for 1.5 s, then turns the stick to Stick and keeps it there for 2 s.
void MeasureTurn(
    ThirdPersonSampleSession& Session,
    const RestHeights& Rest,
    std::string_view Name,
    core::Vec2 Stick,
    bool Sprint,
    i32 StandTicks,
    MotionResults& Results
) {
    ScenarioRun Run(Session, StandTicks);
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM - 10.0}, 0.0f);
    Run.Hold({.Ticks = 90, .MoveAxis = StickForward, .Sprint = Sprint});
    const usize TurnIndex = Run.Hold({.Ticks = 120, .MoveAxis = Stick, .Sprint = Sprint});
    Results.Values[std::format("{}.body_facing_sec", Name)] = TimeToFaceSec(Run.Bodies, TurnIndex);
    Run.Measure(TurnIndex, Rest, {.MeasureFloat = !Sprint}).Report(Name, Results, StandTicks);
    WriteJumpTrace(std::format("gait_{}_{}", Name, StandTicks), Run.Bodies);
}

// Walks or sprints up the 0.2 m stairs to the landing, and walks back down them.
void MeasureStairs(ThirdPersonSampleSession& Session, const RestHeights& Rest, MotionResults& Results) {
    for (const bool Sprint : {false, true}) {
        ScenarioRun Run(Session);
        Run.Start(glm::dvec3{StairsXM, 0.05, -1.0}, 0.0f);
        Run.HoldUntilZ({.MoveAxis = StickForward, .Sprint = Sprint}, -7.0, false, 600);
        REQUIRE(Session.PlayerTransform().Position.Y > StairsLandingTopM - 0.1);
        Run.Measure(1, Rest, {.MeasureFloat = !Sprint}).Report(Sprint ? "stairs_up_sprint" : "stairs_up_walk", Results);
    }
    ScenarioRun Run(Session);
    Run.Start(glm::dvec3{StairsXM, StairsLandingTopM + 0.05, -7.0}, 180.0f);
    Run.HoldUntilZ({.MoveAxis = StickForward}, -1.0, true, 600);
    Run.Measure(1, Rest, {}).Report("stairs_down_walk", Results);
}

// Walks up the 20 degree slope to its platform and back down.
void MeasureSlope(ThirdPersonSampleSession& Session, const RestHeights& Rest, MotionResults& Results) {
    ScenarioRun Up(Session);
    Up.Start(glm::dvec3{SlopeXM, 0.05, -6.0}, 0.0f);
    Up.HoldUntilZ({.MoveAxis = StickForward}, SlopeTopZM - 0.5, false, 600);
    Up.Measure(1, Rest, {}).Report("slope20_up_walk", Results);

    ScenarioRun Down(Session);
    Down.Start(glm::dvec3{SlopeXM, SlopeTopM + 0.05, SlopeTopZM - 1.5}, 180.0f);
    Down.HoldUntilZ({.MoveAxis = StickForward}, -6.0, true, 600);
    Down.Measure(1, Rest, {}).Report("slope20_down_walk", Results);
}

// Writes one line per tick of Bodies (capsule and hips position, grounded, animation) to
// <PLANA_MOTION_JUMP_TRACE>_<name>.csv when that variable is set, to follow a jump tick by tick.
void WriteJumpTrace(std::string_view Name, const std::vector<BodyFrame>& Bodies) {
    const std::string TracePath = platform::ReadEnvironmentVariable("PLANA_MOTION_JUMP_TRACE");
    if (TracePath.empty()) {
        return;
    }
    std::ofstream Trace(std::format("{}_{}.csv", TracePath, Name));
    Trace << "tick,grounded,capsule_x,capsule_y,capsule_z,hips_x,hips_y,hips_z,animation,search\n";
    for (usize Index = 0; Index < Bodies.size(); ++Index) {
        const BodyFrame& Body = Bodies[Index];
        Trace << std::format(
            "{},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{},{}\n",
            Index,
            Body.Grounded ? 1 : 0,
            Body.CapsuleM.x,
            Body.CapsuleM.y,
            Body.CapsuleM.z,
            Body.Hips.x,
            Body.Hips.y,
            Body.Hips.z,
            Body.Animation,
            Body.Search
        );
    }
}

// Jumps from standing, from walking and from sprinting on the flat lane (after 2 s of walking or sprinting), keeping
// the stick for 2 s after the press: the jump and the landing are measured as two scenarios, plus how far the hips dip
// at landing and the time in the air.
void MeasureJumps(ThirdPersonSampleSession& Session, const RestHeights& Rest, MotionResults& Results) {
    struct JumpCase {
        std::string_view Name;
        core::Vec2 Stick;
        bool Sprint = false;
    };
    for (const JumpCase& Case :
         {JumpCase{.Name = "jump_stand", .Stick = core::Vec2{0.0f, 0.0f}},
          JumpCase{.Name = "jump_walk", .Stick = StickForward},
          JumpCase{.Name = "jump_sprint", .Stick = StickForward, .Sprint = true}}) {
        ScenarioRun Run(Session);
        Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
        const bool Moving = Case.Stick.y != 0.0f;
        if (Moving) {
            Run.Hold({.Ticks = 120, .MoveAxis = Case.Stick, .Sprint = Case.Sprint});
        }
        const BodyFrame& Before = Run.Bodies.back();
        const f64 BeforeHipsM = Before.Hips.y - Before.CapsuleM.y;
        const usize JumpIndex = Run.Hold({.Ticks = 120, .MoveAxis = Case.Stick, .Sprint = Case.Sprint, .Jump = true});
        usize Landed = Run.Bodies.size();
        for (usize Index = JumpIndex + 1; Index < Run.Bodies.size(); ++Index) {
            if (Run.Bodies[Index].Grounded && !Run.Bodies[Index - 1].Grounded) {
                Landed = Index;
                break;
            }
        }
        REQUIRE(Landed < Run.Bodies.size());
        // The lowest the hips get against the capsule in the 0.75 s after touching down.
        constexpr usize LandingTicks = 45;
        f64 LowestHipsM = BeforeHipsM;
        for (usize Index = Landed; Index < std::min(Run.Bodies.size(), Landed + LandingTicks); ++Index) {
            LowestHipsM = std::min(LowestHipsM, Run.Bodies[Index].Hips.y - Run.Bodies[Index].CapsuleM.y);
        }
        const std::string Name{Case.Name};
        WriteJumpTrace(Name, Run.Bodies);
        Run.Measure(JumpIndex, Rest, {.MeasureFloat = false}).Report(Name, Results);
        Run.Measure(Landed, Rest, {.MeasureFloat = false}).Report(Name + "_landing", Results);
    }
}

// The committed variants: tests/games/third_person_sample/motion_variants/<id>.variant.json next to <id>.baseline.json.
[[nodiscard]] std::filesystem::path CommittedVariantDirectory() {
    return std::filesystem::path{PLANA_TEST_MOTION_VARIANT_DIR};
}

[[nodiscard]] test::MotionVariant ReadCommittedVariant(std::string_view Id) {
    std::string Error;
    const std::optional<test::MotionVariant> Variant = test::ReadMotionVariantFile(
        CommittedVariantDirectory() / std::format("{}{}", Id, test::MotionVariantFileSuffix),
        Error
    );
    INFO(Error);
    REQUIRE(Variant.has_value());
    return Variant.value_or(test::MotionVariant{});
}

[[nodiscard]] MotionResults MeasureAll(const test::MotionVariant& Variant) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Player.IsValid());
    Session.Step(10);
    // Rest heights come from the scene's own setup, so every setup is measured against the same flat stance.
    const RestHeights Rest = MeasureRestHeights(Session);
    if (std::string VariantError; !test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, VariantError)) {
        FAIL(VariantError);
    }
    // Flat scenarios: the mean of one run per start time; a worst moment is the one of the run with the largest value.
    MotionResults Results;
    for (const i32 StandTicks : StartStandTicks) {
        MotionResults Run;
        MeasureIdle(Session, Rest, StandTicks, Run);
        MeasureGait(Session, Rest, "walk", false, StandTicks, Run);
        MeasureGait(Session, Rest, "sprint", true, StandTicks, Run);
        MeasureTurn(Session, Rest, "walk_turn90", StickRight, false, StandTicks, Run);
        MeasureTurn(Session, Rest, "walk_turn180", StickBack, false, StandTicks, Run);
        MeasureTurn(Session, Rest, "sprint_turn180", StickBack, true, StandTicks, Run);
        for (const auto& [Name, Value] : Run.Values) {
            Results.Values[Name] += Value / static_cast<f64>(StartStandTicks.size());
        }
        for (auto& [Name, Moment] : Run.Worst) {
            const auto Found = Results.Worst.find(Name);
            if (Found == Results.Worst.end() || Moment.Value > Found->second.Value) {
                Results.Worst[Name] = std::move(Moment);
            }
        }
    }
    MeasureJumps(Session, Rest, Results);
    if (!Variant.FlatOnly) {
        MeasureStairs(Session, Rest, Results);
        MeasureSlope(Session, Rest, Results);
    }
    return Results;
}

// How much worse than its baseline a number may get, by its unit: a share of the baseline plus a fixed amount that
// covers rounding and small platform differences (Windows and Linux floating point).
struct Tolerance {
    f64 Share = 0.0;
    f64 Fixed = 0.0;
};

[[nodiscard]] Tolerance ToleranceFor(std::string_view Name) {
    if (Name.ends_with("_cm")) {
        return {.Share = 0.1, .Fixed = 0.5};
    }
    if (Name.ends_with("_deg")) {
        return {.Share = 0.1, .Fixed = 3.0};
    }
    if (Name.ends_with("_sec")) {
        return {.Share = 0.1, .Fixed = 2.0 * TickSec};
    }
    if (Name.ends_with("_mps3")) {
        return {.Share = 0.15, .Fixed = 5.0};
    }
    FAIL_CHECK(std::format("motion metric {} has no known unit suffix (_cm, _deg, _sec, _mps3)", Name));
    return {};
}

[[nodiscard]] f64 Rounded(f64 Value) {
    return std::round(Value * 1000.0) / 1000.0;
}

[[nodiscard]] core::Json ReadBaseline(const std::filesystem::path& Path) {
    if (!std::filesystem::is_regular_file(Path)) {
        return core::Json::MakeObject();
    }
    return test::ReadJsonFile(Path);
}

void WriteBaseline(const std::filesystem::path& Path, const std::map<std::string, f64>& Metrics) {
    core::Json Values = core::Json::MakeObject();
    for (const auto& [Name, Value] : Metrics) {
        Values[Name] = Rounded(Value);
    }
    std::ofstream File(Path, std::ios::binary | std::ios::trunc);
    REQUIRE(File);
    File << core::ToCanonicalJsonText({{"metrics", Values}});
}

// "1.23 s, stand +10, Grounded: walk_forward" for the table; empty when the number has no worst moment.
[[nodiscard]] std::string DescribeMoment(const MotionResults& Results, const std::string& Name) {
    const auto Found = Results.Worst.find(Name);
    if (Found == Results.Worst.end()) {
        return {};
    }
    const WorstMoment& Moment = Found->second;
    return std::format(
        "{:.2f} s, stand +{}, {}",
        static_cast<f64>(Moment.Tick) * TickSec,
        Moment.StartStandTicks,
        Moment.Animation
    );
}

// With PLANA_MOTION_RESULT_DIR set: <dir>/<variant id>.metrics.json with every number and the worst moments.
void WriteResultFile(const test::MotionVariant& Variant, const MotionResults& Results) {
    const std::string Directory = platform::ReadEnvironmentVariable("PLANA_MOTION_RESULT_DIR");
    if (Directory.empty()) {
        return;
    }
    core::Json Values = core::Json::MakeObject();
    for (const auto& [Name, Value] : Results.Values) {
        Values[Name] = Rounded(Value);
    }
    core::Json Moments = core::Json::MakeObject();
    for (const auto& [Name, Moment] : Results.Worst) {
        Moments[Name] = {
            {"value", Rounded(Moment.Value)},
            {"start_stand_ticks", Moment.StartStandTicks},
            {"tick", Moment.Tick},
            {"time_sec", Rounded(static_cast<f64>(Moment.Tick) * TickSec)},
            {"animation", Moment.Animation},
        };
    }
    std::error_code Error;
    std::filesystem::create_directories(Directory, Error);
    const std::filesystem::path Path = std::filesystem::path{Directory} / std::format("{}.metrics.json", Variant.Id);
    std::ofstream File(Path, std::ios::binary | std::ios::trunc);
    REQUIRE(File);
    File << core::ToCanonicalJsonText(
        {{"variant", Variant.Id}, {"title", Variant.Title}, {"metrics", Values}, {"worst_moments", Moments}}
    );
}

// Every number with its baseline as a Markdown table: printed, and added to the GitHub job summary in CI.
void PublishTable(const std::string& Table) {
    std::cout << Table << '\n';
    const std::string SummaryPath = platform::ReadEnvironmentVariable("GITHUB_STEP_SUMMARY");
    if (!SummaryPath.empty()) {
        std::ofstream Summary(SummaryPath, std::ios::app);
        Summary << Table << '\n';
    }
}

// The motion matching setups take minutes: they run when PLANA_MOTION_MATCHING_QUALITY is set (CI sets it for pull
// requests that touch animation, character tuning or motion capture, the same paths as the review movies).
void SkipUnlessMotionMatchingQualityAsked() {
    const std::string Value = platform::ReadEnvironmentVariable("PLANA_MOTION_MATCHING_QUALITY");
    if (Value.empty() || Value == "0") {
        SKIP("set PLANA_MOTION_MATCHING_QUALITY=1 to measure the motion matching setups");
    }
}

// Measures a committed variant and compares every number with its <id>.baseline.json.
void CheckMotionQuality(std::string_view VariantId) {
    const test::MotionVariant Variant = ReadCommittedVariant(VariantId);
    const MotionResults Results = MeasureAll(Variant);
    const std::map<std::string, f64>& Metrics = Results.Values;
    WriteResultFile(Variant, Results);
    const std::filesystem::path BaselinePath =
        CommittedVariantDirectory() / std::format("{}.baseline.json", Variant.Id);
    const std::string UpdateValue = platform::ReadEnvironmentVariable("PLANA_UPDATE_MOTION_BASELINE");
    if (!UpdateValue.empty() && UpdateValue != "0") {
        WriteBaseline(BaselinePath, Metrics);
        WARN("recorded motion quality baselines in " << BaselinePath.string());
    }
    const core::Json BaselineFile = ReadBaseline(BaselinePath);
    const core::Json& Baseline = BaselineFile["metrics"];

    std::ostringstream Table;
    Table << "### Motion quality (Third Person Sample)\n\n"
          << "| metric | baseline | now | limit | | worst moment |\n|---|---:|---:|---:|---|---|\n";
    std::vector<std::string> Failures;
    for (const auto& [Name, Value] : Metrics) {
        if (!Baseline.Contains(Name)) {
            Table << std::format("| {} | none | {:.3f} | | NEW | {} |\n", Name, Value, DescribeMoment(Results, Name));
            Failures.push_back(std::format("{} = {:.3f} has no baseline", Name, Value));
            continue;
        }
        const f64 BaselineValue = Baseline[Name].AsF64().value_or(0.0);
        const Tolerance Allowed = ToleranceFor(Name);
        const f64 Limit = BaselineValue + std::abs(BaselineValue) * Allowed.Share + Allowed.Fixed;
        const f64 Better = BaselineValue - std::abs(BaselineValue) * Allowed.Share - Allowed.Fixed;
        std::string_view Status = "";
        if (Value > Limit) {
            Status = "WORSE";
            Failures.push_back(
                std::format("{} = {:.3f} (baseline {:.3f}, limit {:.3f})", Name, Value, BaselineValue, Limit)
            );
        } else if (Value < Better) {
            Status = "better";
        }
        Table << std::format(
            "| {} | {:.3f} | {:.3f} | {:.3f} | {} | {} |\n",
            Name,
            BaselineValue,
            Value,
            Limit,
            Status,
            DescribeMoment(Results, Name)
        );
    }
    for (const auto& [Name, Value] : Baseline.Members()) {
        if (!Metrics.contains(Name)) {
            Failures.push_back(std::format("baseline {} is no longer measured", Name));
        }
    }
    Table << "\nA number marked better can become the new baseline: run the test with "
             "PLANA_UPDATE_MOTION_BASELINE=1 and commit "
             "tests/games/third_person_sample/motion_variants/*.baseline.json.\n";
    PublishTable(Table.str());

    for (const std::string& Failure : Failures) {
        FAIL_CHECK(Failure << " (an intended change records new baselines with PLANA_UPDATE_MOTION_BASELINE=1)");
    }
    CHECK(Failures.empty());
}

}  // namespace

TEST_CASE(
    "Third Person Sample: motion quality stays within its baselines",
    "[game_project][third_person_sample][anim][motion_quality]"
) {
    CheckMotionQuality("scene");
}

TEST_CASE(
    "Third Person Sample: motion matching quality stays within its baselines, capsule turning itself",
    "[game_project][third_person_sample][anim][motion_quality][motion_matching]"
) {
    SkipUnlessMotionMatchingQualityAsked();
    CheckMotionQuality("motion_matching_o3de");
}

TEST_CASE(
    "Third Person Sample: motion matching quality stays within its baselines, capsule following the animation",
    "[game_project][third_person_sample][anim][motion_quality][motion_matching]"
) {
    SkipUnlessMotionMatchingQualityAsked();
    CheckMotionQuality("motion_matching_o3de_follow");
}

TEST_CASE(
    "Third Person Sample: hybrid locomotion quality stays within its baselines",
    "[game_project][third_person_sample][anim][motion_quality][motion_matching]"
) {
    SkipUnlessMotionMatchingQualityAsked();
    CheckMotionQuality("hybrid_o3de");
}

// Motion matching's root follow keeps the shown body ahead of or behind the capsule by the clip's own travel; a
// teleport is no travel, so after one the body stands on the capsule at once, even when it stands still there (the root
// follow does not pull a standing body across the floor).
TEST_CASE(
    "Third Person Sample: a teleported motion matching player stands on its capsule",
    "[game_project][third_person_sample][anim][motion_quality]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    const test::MotionVariant Variant = ReadCommittedVariant("motion_matching_o3de_follow");
    if (std::string VariantError; !test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, VariantError)) {
        FAIL(VariantError);
    }
    StartScenario(Session, glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
    Session.StepWithStick(90, StickForward, false);
    // The next scenario's start, 10 m back along the lane, then a second of standing.
    StartScenario(Session, glm::dvec3{LaneXM, 0.05, LaneStartZM - 10.0}, 0.0f);
    const core::WorldPosition64& Capsule = Session.PlayerTransform().Position;
    REQUIRE(Session.BoneWorldPosition(Bone::Hips).has_value());
    const core::WorldPosition64 Hips = Session.BoneWorldPosition(Bone::Hips).value_or(Capsule);
    const f64 OffCapsuleM = glm::length(glm::dvec2{Hips.X - Capsule.X, Hips.Z - Capsule.Z});
    INFO("hips " << OffCapsuleM << " m from the capsule seen from above");
    CHECK(OffCapsuleM < 0.15);
}

// Experiments: every <id>.variant.json in PLANA_MOTION_VARIANTS_DIR (MaxMotionVariantsPerRun at most), each in a
// fresh session, measured and written to PLANA_MOTION_RESULT_DIR; nothing is compared here (the comparison page reads
// the result files).
TEST_CASE(
    "Third Person Sample: motion variants in PLANA_MOTION_VARIANTS_DIR are measured",
    "[game_project][third_person_sample][anim][motion_quality][motion_variants]"
) {
    const std::string Directory = platform::ReadEnvironmentVariable("PLANA_MOTION_VARIANTS_DIR");
    if (Directory.empty()) {
        SKIP("set PLANA_MOTION_VARIANTS_DIR (and PLANA_MOTION_RESULT_DIR) to measure locomotion variants");
    }
    REQUIRE_FALSE(platform::ReadEnvironmentVariable("PLANA_MOTION_RESULT_DIR").empty());
    const std::vector<std::filesystem::path> Paths = test::ListMotionVariantFiles(Directory);
    INFO(Directory);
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
        WriteResultFile(Variant, MeasureAll(Variant));
    }
}

#endif
