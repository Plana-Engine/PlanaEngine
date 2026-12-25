#pragma once

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <map>
#include <random>
#include <string>

#include "ThirdPersonSampleSession.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::test::motion_scenarios {

inline constexpr f64 LaneXM = 20.0;
inline constexpr f64 LaneStartZM = 24.0;
inline constexpr f64 StairsXM = -7.0;
inline constexpr f64 StairsLandingTopM = 1.2;
inline constexpr f64 SlopeXM = -15.0;
inline constexpr f64 SlopeTopM = 1.5;
inline constexpr f64 SlopeTopZM = -12.0;

inline constexpr core::Vec2 StickForward{0.0f, 1.0f};
inline constexpr core::Vec2 StickBack{0.0f, -1.0f};
inline constexpr core::Vec2 StickRight{1.0f, 0.0f};

struct StickHold {
    i32 Ticks = 0;
    core::Vec2 MoveAxis{0.0f, 0.0f};
    bool Sprint = false;
    bool Jump = false;
};

// A player's stick: it changes at any moment of a step. It turns back before the player leaves the open floor.
class WanderingStick final {
public:
    static constexpr glm::dvec3 StartM{LaneXM, 0.05, LaneStartZM - 12.0};
    static constexpr i32 InputCount = 16;

    explicit WanderingStick(u32 Seed)
        : Random(Seed) {}

    [[nodiscard]] StickHold Next(const core::WorldPosition64& Player) {
        constexpr f64 TurnBackDistanceM = 7.0;
        const glm::dvec2 ToStartM{StartM.x - Player.X, StartM.z - Player.Z};
        const f32 AngleRad = glm::radians(static_cast<f32>(Below(24) * 15));
        const bool TooFar = glm::length(ToStartM) > TurnBackDistanceM;
        const core::Vec2 Stick = TooFar ? core::Vec2{glm::normalize(glm::dvec2{ToStartM.x, -ToStartM.y})}
                                        : std::sin(AngleRad) * StickRight + std::cos(AngleRad) * StickForward;
        const bool LetGo = !TooFar && Below(6) == 0;
        const i32 Ticks = 20 + Below(80);
        return {.Ticks = Ticks, .MoveAxis = LetGo ? core::Vec2{0.0f, 0.0f} : Stick, .Sprint = Below(2) == 0};
    }

private:
    [[nodiscard]] i32 Below(u32 Count) {
        return static_cast<i32>(Random() % Count);
    }

    std::minstd_rand Random;
};

inline void StartScenario(ThirdPersonSampleSession& Session, const glm::dvec3& Position, f32 YawDeg) {
    Session.SetCamera(YawDeg, 15.0f);
    Session.PlacePlayer(core::WorldPosition64{Position.x, Position.y, Position.z}, YawDeg);
    Session.Step(60);
}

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
        Run->ActiveCustomStateName.GetText(),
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
    if (const std::string Landing = Animation.StringOr("landing_clip"); !Landing.empty()) {
        Name += std::format(" + landing: {}", Landing);
    }
    Names.emplace(Key, Name);
    return Name;
}

}  // namespace plana::test::motion_scenarios
