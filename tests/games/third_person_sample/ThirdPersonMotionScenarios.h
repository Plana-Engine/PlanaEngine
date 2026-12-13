#pragma once

// Where and how the Third Person Sample player is driven in the motion scenarios: the motion quality metrics
// (TestMotionQuality.cpp) and the review movies of the same moves (TestMotionReviewMovies.cpp) share these, so a clip
// shows exactly the motion the numbers measure.

#include <algorithm>
#include <format>
#include <iterator>
#include <map>
#include <string>

#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::test::motion_scenarios {

// An open, flat lane of the sample scene (game://scenes/third_person_sample.scene.json keeps x > 12 empty).
inline constexpr f64 LaneXM = 20.0;
inline constexpr f64 LaneStartZM = 24.0;
// Must match the side stations in the sample scene: 0.2 m steps from z = -3 to the landing at 1.2 m, and the 20 degree
// slope at x = -15 up to 1.5 m at z = -12.
inline constexpr f64 StairsXM = -7.0;
inline constexpr f64 StairsLandingTopM = 1.2;
inline constexpr f64 SlopeXM = -15.0;
inline constexpr f64 SlopeTopM = 1.5;
inline constexpr f64 SlopeTopZM = -12.0;

inline constexpr core::Vec2 StickForward{0.0f, 1.0f};
inline constexpr core::Vec2 StickBack{0.0f, -1.0f};
inline constexpr core::Vec2 StickRight{1.0f, 0.0f};

// Stick input held for a number of ticks.
struct StickHold {
    i32 Ticks = 0;
    core::Vec2 MoveAxis{0.0f, 0.0f};
    bool Sprint = false;
    // Presses jump on the first tick.
    bool Jump = false;
};

// Puts the player at Position facing YawDeg with the camera behind it, and lets it stand still for a second.
inline void StartScenario(ThirdPersonSampleSession& Session, const glm::dvec3& Position, f32 YawDeg) {
    Session.SetCamera(YawDeg, 15.0f);
    Session.PlacePlayer(core::WorldPosition64{Position.x, Position.y, Position.z}, YawDeg);
    Session.Step(60);
}

// "<state>: <clip>[ + landing: <clip>]" of the player this tick: the clip motion matching plays, else the heaviest
// blend space clip, else the state's own clip (the one picked for the speed), and the landing clip laid over it. The
// animation engine's inspection is slow for every tick, so each name is looked up once per state, motion matching clip,
// heaviest blend space clip, state clip and landing clip, and kept in Names.
[[nodiscard]] inline std::string DescribeAnimation(
    const ThirdPersonSampleSession& Session,
    std::map<std::string, std::string>& Names
) {
    const auto* Run = Session.Engine.GetWorld().TryGet<anim::AnimatorRuntimeComponent>(Session.Player);
    if (Run == nullptr) {
        return {};
    }
    const auto Heaviest = std::ranges::max_element(Run->BlendWeights);
    const std::string Key = std::format(
        "{}/{}/{}/{}/{}/{}",
        core::EnumName(Run->ActiveState),
        Run->ActiveCustomStateName,
        Run->MotionMatching.Active ? Run->MotionMatching.ClipIndex : -1,
        Heaviest == Run->BlendWeights.end() ? -1 : std::distance(Run->BlendWeights.begin(), Heaviest),
        Run->StateMovingClip,
        Run->LandingTimeSec >= 0.0f ? Run->LandingMovingClip : -2
    );
    if (const auto Found = Names.find(Key); Found != Names.end()) {
        return Found->second;
    }
    const core::Json Animation =
        Session.Engine.GetAnimationEngine().InspectEntity(Session.Engine.GetWorld(), Session.Player);
    std::string Clip = Animation.StringOr("active_clip");
    if (!Animation["motion_matching"]["active"].AsBool().value_or(false)) {
        f64 HeaviestWeight = 0.0;
        if (const core::Json* const Blend = Animation.Find("blend_space_2d"); Blend != nullptr && Blend->IsArray()) {
            for (const core::Json& Entry : Blend->Elements()) {
                const f64 Weight = Entry["weight"].AsF64().value_or(0.0);
                if (Weight > HeaviestWeight) {
                    HeaviestWeight = Weight;
                    Clip = Entry.StringOr("clip");
                }
            }
        }
    }
    const std::string State = Animation.StringOr("active_custom_state");
    std::string Name = std::format("{}: {}", State.empty() ? Animation.StringOr("active_state") : State, Clip);
    // A landing clip laid over the pose shows more than the clip under it.
    if (const std::string Landing = Animation.StringOr("landing_clip"); !Landing.empty()) {
        Name += std::format(" + landing: {}", Landing);
    }
    Names.emplace(Key, Name);
    return Name;
}

}  // namespace plana::test::motion_scenarios
