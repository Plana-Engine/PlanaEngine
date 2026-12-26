// No number here fails the test: how natural motion looks is judged by video.
// PLANA_MOTION_RESULT_DIR also writes each variant's numbers to <dir>/<variant id>.metrics.json and every tick of its
// pose to <dir>/<variant id>.trace.json (scripts/capture/motion_trace.py reads it), and PLANA_MOTION_VARIANTS_DIR
// measures the variants of another folder.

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
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/platform/Process.h"

#if defined(PLANA_TEST_CONTENT_DIR) && defined(PLANA_TEST_MOTION_VARIANT_DIR)

namespace {

using namespace plana;
using test::ThirdPersonSampleSession;
using Bone = asset::HumanoidBoneId;
using namespace test::motion_scenarios;

constexpr f64 TickSec = 1.0 / 60.0;
constexpr f64 ContactHeightM = 0.025;
constexpr f64 ContactVerticalMps = 0.8;
constexpr i32 MinContactTicks = 3;
constexpr f64 MinKneeBendM = 0.02;
constexpr f64 MinFootLengthM = 0.04;
constexpr f64 MinFootFlatShare = 0.7;
constexpr f64 FacingToleranceDeg = 15.0;
constexpr f64 StoppedSpeedMps = 0.05;

constexpr std::array<std::string_view, 2> SideNames = {"left", "right"};

constexpr std::array<Bone, 22> TracedBones = {
    Bone::Hips,          Bone::Spine,         Bone::Chest,         Bone::UpperChest,    Bone::Neck,
    Bone::Head,          Bone::LeftShoulder,  Bone::LeftUpperArm,  Bone::LeftLowerArm,  Bone::LeftHand,
    Bone::RightShoulder, Bone::RightUpperArm, Bone::RightLowerArm, Bone::RightHand,     Bone::LeftUpperLeg,
    Bone::LeftLowerLeg,  Bone::LeftFoot,      Bone::LeftToes,      Bone::RightUpperLeg, Bone::RightLowerLeg,
    Bone::RightFoot,     Bone::RightToes,
};

[[nodiscard]] glm::dvec3 ToVector(const core::WorldPosition64& Position) {
    return {Position.X, Position.Y, Position.Z};
}

[[nodiscard]] glm::dvec3 Flat(const glm::dvec3& Vector) {
    return {Vector.x, 0.0, Vector.z};
}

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
    f64 AnkleAboveGroundM = 0.0;
    f64 ToesAboveGroundM = 0.0;
};

struct PalmPoints {
    glm::dvec3 Hand{0.0};
    glm::dvec3 IndexProximal{0.0};
    glm::dvec3 MiddleProximal{0.0};
    glm::dvec3 LittleProximal{0.0};
};

struct BodyFrame {
    glm::dvec3 Hips{0.0};
    glm::dvec3 Head{0.0};
    std::array<glm::dvec3, 2> Hands{};
    std::array<LegPoints, 2> Legs{};
    std::array<std::optional<PalmPoints>, 2> Palms{};
    glm::dvec3 CapsuleVelocityMps{0.0};
    glm::dvec3 CapsuleM{0.0};
    bool Grounded = false;
    std::string Animation;
    i32 ClipIndex = -1;
    f64 SearchCost = 0.0;
    anim::MotionCostBreakdown BestCost;
    std::array<glm::dvec2, anim::MotionTrajectoryTimesSec.size()> PredictedPathM{};
    std::array<glm::dvec3, TracedBones.size()> TracedM{};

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
        FAIL_CHECK("the avatar maps no " << core::EnumName(Id) << " bone");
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
        Body.ClipIndex = Run->MotionMatching.ClipIndex;
        Body.SearchCost = Run->MotionMatching.CurrentBreakdown.Total();
        Body.BestCost = Run->MotionMatching.BestBreakdown;
        Body.PredictedPathM = Run->MotionMatching.PredictedPathWorldM;
    }
    for (usize Index = 0; Index < TracedBones.size(); ++Index) {
        Body.TracedM[Index] = RequireBone(Session, TracedBones[Index]);
    }
    return Body;
}

[[nodiscard]] glm::dvec3 PalmNormal(const PalmPoints& Palm, usize Side) {
    const glm::dvec3 Fingers = Palm.MiddleProximal - Palm.Hand;
    const glm::dvec3 Across = Palm.IndexProximal - Palm.LittleProximal;
    return Side == 0 ? glm::cross(Fingers, Across) : glm::cross(Across, Fingers);
}

struct RestHeights {
    std::array<f64, 2> AnkleM{};
    std::array<f64, 2> ToesM{};
};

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

struct WorstMoment {
    f64 Value = 0.0;
    i32 StartStandTicks = 0;
    usize Tick = 0;
    std::string Animation;
};

struct MotionResults {
    std::map<std::string, f64> Values;
    std::map<std::string, WorstMoment> Worst;
    core::Json Traces = core::Json::MakeArray();
    core::Json Controller = core::Json::MakeObject();
};

struct ScenarioOptions {
    bool MeasureFloat = true;
    bool MeasureStandingPose = false;
};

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
        const glm::dvec3 HipsOffsetM = Body.Hips - Body.CapsuleM;
        if (Ticks > 0) {
            RaiseMax(MaxBodyPopM, glm::length(HipsOffsetM - PreviousHipsOffsetM), "body_pop_max_cm");
        }
        PreviousHipsOffsetM = HipsOffsetM;
        ++Ticks;
    }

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
        WorstMoment Start;
    };

    struct StepSlide {
        f64 SlideM = 0.0;
        WorstMoment Start;
    };

    void RaiseMax(f64& Max, f64 Value, std::string_view Metric) {
        if (Value > Max) {
            Max = Value;
            Worst[std::string(Metric)] = Now;
        }
    }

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
            if (BallAboveRestM > ContactHeightM || BallVerticalMps >= ContactVerticalMps) {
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
            if (Contacts[Side].Active && glm::length(KneeBend) >= MinKneeBendM) {
                RaiseMax(MaxKneeOffToeDeg, AngleBetweenDeg(KneeBend, FootForward), "knee_off_toe_direction_max_deg");
            }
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

constexpr std::array<i32, 3> StartStandTicks{0, 10, 20};

class ScenarioRun final {
public:
    explicit ScenarioRun(ThirdPersonSampleSession& Sample, i32 InStandTicks = 0)
        : Session(Sample)
        , StandTicks(InStandTicks) {}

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

    usize Hold(const StickHold& Input) {
        const usize First = Bodies.size();
        for (i32 Tick = 0; Tick < Input.Ticks; ++Tick) {
            Session.StepWithStick(1, Input.MoveAxis, Input.Sprint, Input.Jump && Tick == 0);
            Bodies.push_back(ReadBody(Session, AnimationNames));
        }
        return First;
    }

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

[[nodiscard]] f64 TimeToStopSec(const std::vector<BodyFrame>& Bodies, usize First) {
    for (usize Index = First; Index < Bodies.size(); ++Index) {
        if (Bodies[Index].CapsuleSpeedMps() < StoppedSpeedMps) {
            return static_cast<f64>(Index - First + 1) * TickSec;
        }
    }
    FAIL_CHECK("the capsule did not stop");
    return 0.0;
}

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

[[nodiscard]] f64 Rounded(f64 Value) {
    return std::round(Value * 1000.0) / 1000.0;
}

[[nodiscard]] f64 RoundedToMicron(f64 Value) {
    return std::round(Value * 1.0e6) / 1.0e6;
}

// ActionTick: the first tick of the stick or jump input the scenario is about; the ticks before it lead up to it.
void AddTrace(
    std::string_view Name,
    i32 StandTicks,
    usize ActionTick,
    const std::vector<BodyFrame>& Bodies,
    MotionResults& Results
) {
    if (platform::ReadEnvironmentVariable("PLANA_MOTION_RESULT_DIR").empty()) {
        return;
    }
    core::Json Animations = core::Json::MakeArray();
    core::Json Grounded = core::Json::MakeArray();
    core::Json Clips = core::Json::MakeArray();
    core::Json Costs = core::Json::MakeArray();
    core::Json BestCosts = core::Json::MakeArray();
    core::Json PredictedM = core::Json::MakeArray();
    core::Json CapsuleM = core::Json::MakeArray();
    core::Json BonesM = core::Json::MakeArray();
    const auto PushPoint = [](core::Json& Array, const glm::dvec3& PointM) {
        Array.PushBack(RoundedToMicron(PointM.x));
        Array.PushBack(RoundedToMicron(PointM.y));
        Array.PushBack(RoundedToMicron(PointM.z));
    };
    for (const BodyFrame& Body : Bodies) {
        Animations.PushBack(Body.Animation);
        Grounded.PushBack(Body.Grounded);
        Clips.PushBack(Body.ClipIndex);
        Costs.PushBack(Rounded(Body.SearchCost));
        const anim::MotionCostBreakdown& Best = Body.BestCost;
        for (const f32 Cost :
             {Best.FootPosition + Best.FootVelocity + Best.HipsVelocity,
              Best.TrajectoryPosition,
              Best.TrajectoryDirection,
              Best.PastTrajectoryPosition + Best.PastTrajectoryDirection,
              Best.GaitMismatch}) {
            BestCosts.PushBack(Rounded(static_cast<f64>(Cost)));
        }
        for (const glm::dvec2& PointM : Body.PredictedPathM) {
            PredictedM.PushBack(RoundedToMicron(PointM.x));
            PredictedM.PushBack(RoundedToMicron(PointM.y));
        }
        PushPoint(CapsuleM, Body.CapsuleM);
        for (const glm::dvec3& PointM : Body.TracedM) {
            PushPoint(BonesM, PointM);
        }
    }
    Results.Traces.PushBack({
        {"name", std::string(Name)},
        {"start_stand_ticks", StandTicks},
        {"action_tick", ActionTick},
        {"animation", std::move(Animations)},
        {"grounded", std::move(Grounded)},
        {"clip", std::move(Clips)},
        {"search_cost", std::move(Costs)},
        {"best_cost_parts", std::move(BestCosts)},
        {"predicted_path_m", std::move(PredictedM)},
        {"capsule_m", std::move(CapsuleM)},
        {"bones_m", std::move(BonesM)},
    });
}

void MeasureIdle(ThirdPersonSampleSession& Session, const RestHeights& Rest, i32 StandTicks, MotionResults& Results) {
    ScenarioRun Run(Session, StandTicks);
    Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
    const usize First = Run.Hold({.Ticks = 180});
    Run.Measure(First, Rest, {.MeasureStandingPose = true}).Report("idle", Results, StandTicks);
    AddTrace("idle", StandTicks, First, Run.Bodies, Results);
}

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
    AddTrace(Name, StandTicks, StartIndex, Run.Bodies, Results);
}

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
    AddTrace(Name, StandTicks, TurnIndex, Run.Bodies, Results);
}

// The starts, turns and speed changes the scored scenarios leave out, traced so that a clip made for one can show its
// effect.
void TraceOtherMoves(ThirdPersonSampleSession& Session, MotionResults& Results) {
    const auto Trace = [&](const std::string& Name, const StickHold& Before, const StickHold& After) {
        ScenarioRun Run(Session);
        Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM - 10.0}, 0.0f);
        Run.Hold(Before);
        const usize ActionTick = Run.Hold(After);
        AddTrace(Name, 0, ActionTick, Run.Bodies, Results);
    };
    for (const bool Sprint : {false, true}) {
        const std::string_view Gait = Sprint ? "sprint" : "walk";
        const StickHold Ahead{.Ticks = 90, .MoveAxis = StickForward, .Sprint = Sprint};
        for (const i32 AngleDeg : {45, 90, 135, 180}) {
            const f32 AngleRad = glm::radians(static_cast<f32>(AngleDeg));
            const core::Vec2 Stick = std::sin(AngleRad) * StickRight + std::cos(AngleRad) * StickForward;
            const StickHold Turned{.Ticks = 120, .MoveAxis = Stick, .Sprint = Sprint};
            Trace(std::format("{}_start{}", Gait, AngleDeg), {.Ticks = 30}, Turned);
            const std::string TurnName = std::format("{}_turn{}", Gait, AngleDeg);
            if (TurnName != "walk_turn90" && TurnName != "walk_turn180" && TurnName != "sprint_turn180") {
                Trace(TurnName, Ahead, Turned);
            }
        }
        Trace(
            Sprint ? "sprint_to_walk" : "walk_to_sprint",
            Ahead,
            {.Ticks = 120, .MoveAxis = StickForward, .Sprint = !Sprint}
        );
    }
}

// The same input at eight moments of the stride: a turn that looks right at one of them can stumble at another.
void TraceStridePhases(ThirdPersonSampleSession& Session, MotionResults& Results) {
    constexpr i32 PhaseCount = 8;
    for (const bool Sprint : {false, true}) {
        const i32 StrideTicks = Sprint ? 42 : 64;
        for (const i32 AngleDeg : {0, 90, 135, 180}) {
            const f32 AngleRad = glm::radians(static_cast<f32>(AngleDeg));
            const core::Vec2 Turned = std::sin(AngleRad) * StickRight + std::cos(AngleRad) * StickForward;
            for (i32 Phase = 0; Phase < PhaseCount; ++Phase) {
                ScenarioRun Run(Session);
                Run.Start(glm::dvec3{LaneXM, 0.05, LaneStartZM - 10.0}, 0.0f);
                Run.Hold({.Ticks = 120 + StrideTicks * Phase / PhaseCount, .MoveAxis = StickForward, .Sprint = Sprint});
                const usize ActionTick = Run.Hold(
                    {.Ticks = 100, .MoveAxis = AngleDeg == 0 ? core::Vec2{0.0f, 0.0f} : Turned, .Sprint = Sprint}
                );
                const std::string Move = AngleDeg == 0 ? "stop" : std::format("turn{}", AngleDeg);
                AddTrace(
                    std::format("{}_{}_phase{}", Sprint ? "sprint" : "walk", Move, Phase),
                    0,
                    ActionTick,
                    Run.Bodies,
                    Results
                );
            }
        }
    }
}

void TraceWandering(ThirdPersonSampleSession& Session, MotionResults& Results) {
    for (u32 Seed = 1; Seed <= 12; ++Seed) {
        WanderingStick Stick(Seed);
        ScenarioRun Run(Session);
        Run.Start(WanderingStick::StartM, 0.0f);
        const usize First = Run.Hold({.Ticks = 1});
        for (i32 Input = 0; Input < WanderingStick::InputCount; ++Input) {
            Run.Hold(Stick.Next(Session.PlayerTransform().Position));
        }
        AddTrace(std::format("wander{}", Seed), 0, First, Run.Bodies, Results);
    }
}

void MeasureStairs(ThirdPersonSampleSession& Session, const RestHeights& Rest, MotionResults& Results) {
    for (const bool Sprint : {false, true}) {
        ScenarioRun Run(Session);
        Run.Start(glm::dvec3{StairsXM, 0.05, -1.0}, 0.0f);
        Run.HoldUntilZ({.MoveAxis = StickForward, .Sprint = Sprint}, -7.0, false, 600);
        REQUIRE(Session.PlayerTransform().Position.Y > StairsLandingTopM - 0.1);
        const std::string_view Name = Sprint ? "stairs_up_sprint" : "stairs_up_walk";
        Run.Measure(1, Rest, {.MeasureFloat = !Sprint}).Report(Name, Results);
        AddTrace(Name, 0, 1, Run.Bodies, Results);
    }
    ScenarioRun Run(Session);
    Run.Start(glm::dvec3{StairsXM, StairsLandingTopM + 0.05, -7.0}, 180.0f);
    Run.HoldUntilZ({.MoveAxis = StickForward}, -1.0, true, 600);
    Run.Measure(1, Rest, {}).Report("stairs_down_walk", Results);
    AddTrace("stairs_down_walk", 0, 1, Run.Bodies, Results);
}

void MeasureSlope(ThirdPersonSampleSession& Session, const RestHeights& Rest, MotionResults& Results) {
    ScenarioRun Up(Session);
    Up.Start(glm::dvec3{SlopeXM, 0.05, -6.0}, 0.0f);
    Up.HoldUntilZ({.MoveAxis = StickForward}, SlopeTopZM - 0.5, false, 600);
    Up.Measure(1, Rest, {}).Report("slope20_up_walk", Results);
    AddTrace("slope20_up_walk", 0, 1, Up.Bodies, Results);

    ScenarioRun Down(Session);
    Down.Start(glm::dvec3{SlopeXM, SlopeTopM + 0.05, SlopeTopZM - 1.5}, 180.0f);
    Down.HoldUntilZ({.MoveAxis = StickForward}, -6.0, true, 600);
    Down.Measure(1, Rest, {}).Report("slope20_down_walk", Results);
    AddTrace("slope20_down_walk", 0, 1, Down.Bodies, Results);
}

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
        constexpr usize LandingTicks = 45;
        f64 LowestHipsM = BeforeHipsM;
        for (usize Index = Landed; Index < std::min(Run.Bodies.size(), Landed + LandingTicks); ++Index) {
            LowestHipsM = std::min(LowestHipsM, Run.Bodies[Index].Hips.y - Run.Bodies[Index].CapsuleM.y);
        }
        const std::string Name{Case.Name};
        AddTrace(Name, 0, JumpIndex, Run.Bodies, Results);
        Run.Measure(JumpIndex, Rest, {.MeasureFloat = false}).Report(Name, Results);
        Run.Measure(Landed, Rest, {.MeasureFloat = false}).Report(Name + "_landing", Results);
    }
}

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
    const RestHeights Rest = MeasureRestHeights(Session);
    if (std::string VariantError; !test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, VariantError)) {
        FAIL(VariantError);
    }
    MotionResults Results;
    const auto& Controller = Session.Engine.GetWorld().Get<physics::CharacterControllerComponent>(Session.Player);
    Results.Controller = {
        {"walk_speed_mps", Controller.WalkSpeedMps},
        {"sprint_speed_mps", Controller.SprintSpeedMps},
        {"ground_acceleration_mps2", Controller.GroundAccelerationMps2},
        {"ground_full_speed_sec", Controller.GroundFullSpeedSec},
        {"ground_deceleration_mps2", Controller.GroundDecelerationMps2},
        {"turn_speed_deg_per_sec", Controller.TurnSpeedDegPerSec},
        {"ground_turn_friction_per_sec", Controller.GroundTurnFrictionPerSec},
        {"face_before_accelerating", Controller.FaceBeforeAccelerating},
    };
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
        for (core::Json& Trace : Run.Traces.Elements()) {
            Results.Traces.PushBack(std::move(Trace));
        }
    }
    if (!platform::ReadEnvironmentVariable("PLANA_MOTION_RESULT_DIR").empty()) {
        TraceOtherMoves(Session, Results);
        TraceWandering(Session, Results);
        TraceStridePhases(Session, Results);
    }
    MeasureJumps(Session, Rest, Results);
    if (!Variant.FlatOnly) {
        MeasureStairs(Session, Rest, Results);
        MeasureSlope(Session, Rest, Results);
    }
    return Results;
}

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

    core::Json Bones = core::Json::MakeArray();
    for (const Bone Id : TracedBones) {
        Bones.PushBack(std::string(core::EnumName(Id)));
    }
    const std::filesystem::path TracePath = std::filesystem::path{Directory} / std::format("{}.trace.json", Variant.Id);
    std::ofstream TraceFile(TracePath, std::ios::binary | std::ios::trunc);
    REQUIRE(TraceFile);
    TraceFile << core::ToCompactJsonText({
        {"tick_sec", TickSec},
        {"bones", std::move(Bones)},
        {"controller", Results.Controller},
        {"scenarios", Results.Traces},
    });
}

void PublishTable(const std::string& Table) {
    std::cout << Table << '\n';
    const std::string SummaryPath = platform::ReadEnvironmentVariable("GITHUB_STEP_SUMMARY");
    if (!SummaryPath.empty()) {
        std::ofstream Summary(SummaryPath, std::ios::app);
        Summary << Table << '\n';
    }
}

void SkipUnlessOtherSetupsAsked() {
    const std::string Value = platform::ReadEnvironmentVariable("PLANA_MOTION_MATCHING_QUALITY");
    if (Value.empty() || Value == "0") {
        SKIP("set PLANA_MOTION_MATCHING_QUALITY=1 to measure the setups other than the scene's");
    }
}

void MeasureCommittedVariant(std::string_view VariantId) {
    const test::MotionVariant Variant = ReadCommittedVariant(VariantId);
    const MotionResults Results = MeasureAll(Variant);
    WriteResultFile(Variant, Results);
    std::ostringstream Table;
    Table << std::format("### Motion quality (Third Person Sample, {})\n\n", Variant.Id)
          << "| metric | now | worst moment |\n|---|---:|---|\n";
    for (const auto& [Name, Value] : Results.Values) {
        Table << std::format("| {} | {:.3f} | {} |\n", Name, Value, DescribeMoment(Results, Name));
    }
    PublishTable(Table.str());
}

}  // namespace

TEST_CASE(
    "Third Person Sample: motion quality of the scene setup is measured",
    "[game_project][third_person_sample][anim][motion_quality][slow]"
) {
    MeasureCommittedVariant("scene");
}

TEST_CASE(
    "Third Person Sample: motion quality of motion matching is measured",
    "[game_project][third_person_sample][anim][motion_quality][motion_matching]"
) {
    SkipUnlessOtherSetupsAsked();
    MeasureCommittedVariant("motion_matching_o3de");
}

TEST_CASE(
    "Third Person Sample: motion quality of motion matching is measured, capsule following the animation",
    "[game_project][third_person_sample][anim][motion_quality][motion_matching]"
) {
    SkipUnlessOtherSetupsAsked();
    MeasureCommittedVariant("motion_matching_o3de_follow");
}

TEST_CASE(
    "Third Person Sample: motion quality of hybrid locomotion is measured",
    "[game_project][third_person_sample][anim][motion_quality][motion_matching]"
) {
    SkipUnlessOtherSetupsAsked();
    MeasureCommittedVariant("hybrid_o3de");
}

TEST_CASE(
    "Third Person Sample: a teleported motion matching player stands on its capsule",
    "[game_project][third_person_sample][anim][motion_quality][slow]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    const test::MotionVariant Variant = ReadCommittedVariant("motion_matching_o3de_follow");
    if (std::string VariantError; !test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, VariantError)) {
        FAIL(VariantError);
    }
    StartScenario(Session, glm::dvec3{LaneXM, 0.05, LaneStartZM}, 0.0f);
    Session.StepWithStick(90, StickForward, false);
    StartScenario(Session, glm::dvec3{LaneXM, 0.05, LaneStartZM - 10.0}, 0.0f);
    const core::WorldPosition64& Capsule = Session.PlayerTransform().Position;
    REQUIRE(Session.BoneWorldPosition(Bone::Hips).has_value());
    const core::WorldPosition64 Hips = Session.BoneWorldPosition(Bone::Hips).value_or(Capsule);
    const f64 OffCapsuleM = glm::length(glm::dvec2{Hips.X - Capsule.X, Hips.Z - Capsule.Z});
    INFO("hips " << OffCapsuleM << " m from the capsule seen from above");
    CHECK(OffCapsuleM < 0.15);
}

TEST_CASE(
    "Third Person Sample: a motion matching player that aims runs any way with its aim clips and keeps facing the aim",
    "[game_project][third_person_sample][anim][motion_quality][slow]"
) {
    ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    const test::MotionVariant Variant = ReadCommittedVariant("motion_matching_o3de_follow");
    if (std::string VariantError; !test::ApplyMotionVariant(Session.Engine, Session.Player, Variant, VariantError)) {
        FAIL(VariantError);
    }
    StartScenario(Session, glm::dvec3{LaneXM, 0.05, LaneStartZM - 12.0}, 0.0f);
    const auto MoveInput = [&]() -> physics::CharacterMoveInputComponent& {
        return Session.Engine.GetWorld().Get<physics::CharacterMoveInputComponent>(Session.Player);
    };
    MoveInput().FacingYawRad = core::Radians{0.0f};
    std::map<std::string, std::string> Names;
    for (const core::Vec2& Stick : {StickRight, -StickRight, StickBack, StickForward}) {
        CAPTURE(Stick.x, Stick.y);
        Session.StepWithStick(60, Stick, true);
        const core::WorldPosition64 From = Session.PlayerTransform().Position;
        Session.StepWithStick(30, Stick, true);
        const core::WorldPosition64 To = Session.PlayerTransform().Position;
        const core::Vec2 TravelM{static_cast<f32>(To.X - From.X), static_cast<f32>(From.Z - To.Z)};
        CHECK(glm::dot(TravelM, Stick) / 0.5f > 2.0f);
        CHECK(glm::dot(TravelM, Stick) > 0.95f * glm::length(TravelM));
        CHECK(std::abs(glm::degrees(core::YawRadOf(Session.PlayerTransform().GetForward()))) < 15.0f);
        CHECK((Stick == StickForward || DescribeAnimation(Session, Names).contains("_Aim")));
    }
    MoveInput().FacingYawRad.reset();
    Session.StepWithStick(120, StickRight, true);
    CHECK_FALSE(DescribeAnimation(Session, Names).contains("_Aim"));
}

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
