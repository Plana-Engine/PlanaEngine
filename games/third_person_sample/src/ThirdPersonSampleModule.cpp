#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include <cmath>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>

#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::third_person_sample {

namespace {

// The first enabled player-controlled character, in deterministic entity order.
[[nodiscard]] std::optional<world::EntityId> FindPlayer(world::World& WorldRef) {
    std::optional<world::EntityId> Player;
    WorldRef.EachDeterministic<physics::CharacterControllerComponent, world::TransformComponent>(
        [&Player](
            world::EntityId Ent,
            const physics::CharacterControllerComponent& Char,
            const world::TransformComponent&
        ) {
            if (!Player.has_value() && Char.Enabled && Char.PlayerControlled) {
                Player = Ent;
            }
        }
    );
    return Player;
}

[[nodiscard]] bool IsInsideBox(
    const core::WorldPos64& Point,
    const core::WorldPos64& Center,
    const core::Vec3& HalfExtentsM
) noexcept {
    const core::DVec3 Offset = Point.OffsetFrom(Center);
    return std::abs(Offset.x) <= static_cast<f64>(HalfExtentsM.x) &&
        std::abs(Offset.y) <= static_cast<f64>(HalfExtentsM.y) &&
        std::abs(Offset.z) <= static_cast<f64>(HalfExtentsM.z);
}

void CheckCourseGoals(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step) {
    if (Context.ActiveWorld == nullptr) {
        return;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const std::optional<world::EntityId> Player = FindPlayer(WorldRef);
    if (!Player.has_value()) {
        return;
    }
    const world::TransformComponent* PlayerTransform = WorldRef.TryGet<world::TransformComponent>(*Player);
    if (PlayerTransform == nullptr) {
        return;
    }
    const core::WorldPos64 Feet = PlayerTransform->Position;
    WorldRef.EachDeterministic<CourseGoalComponent, world::TransformComponent>(
        [&](world::EntityId, CourseGoalComponent& Goal, const world::TransformComponent& GoalTransform) {
            if (!Goal.Enabled || Goal.Reached) {
                return;
            }
            if (IsInsideBox(Feet, GoalTransform.Position, Goal.HalfExtentsM)) {
                Goal.Reached = true;
                Goal.ReachedSimTick = Step.SimTick;
            }
        }
    );
}

[[nodiscard]] nlohmann::json PositionToJson(const core::WorldPos64& Position) {
    return nlohmann::json::array({Position.X, Position.Y, Position.Z});
}

}  // namespace

const core::TypeDescriptor& CourseGoalComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseGoalComponent>(
            "CourseGoal",
            "Third-person sample course goal: an axis-aligned box around the entity the player must reach."
        )
            .Field("Enabled", &CourseGoalComponent::Enabled)
            .Field("HalfExtentsM", &CourseGoalComponent::HalfExtentsM)
            .Field("Reached", &CourseGoalComponent::Reached, TelemetryFlags)
            .Field("ReachedSimTick", &CourseGoalComponent::ReachedSimTick, TelemetryFlags)
            .Build();
    return Descriptor;
}

void ThirdPersonSampleModule::OnRegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<CourseGoalComponent>();
}

bool ThirdPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) {
    // After physics has moved the character this tick, so the goal sees where the player actually stands.
    gameplay::GameSystemDesc Desc{};
    Desc.Name = "third_person_sample.course_goal";
    Desc.Stage = gameplay::GameSystemStage::PostPhysics;
    Desc.Reads = {"CharacterController", "Transform"};
    Desc.Writes = {"CourseGoal"};
    Desc.Run = CheckCourseGoals;
    return Systems.Add(std::move(Desc), OutError);
}

nlohmann::json ThirdPersonSampleModule::Inspect(const gameplay::GameModuleContext& Context) const {
    nlohmann::json Json = nlohmann::json::object();
    if (Context.ActiveWorld == nullptr) {
        return Json;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const auto NameOf = [&WorldRef](world::EntityId Ent) {
        const auto* NameComp = WorldRef.TryGet<world::NameComponent>(Ent);
        return NameComp != nullptr ? NameComp->Name : std::string{};
    };

    nlohmann::json Player = nullptr;
    if (const std::optional<world::EntityId> PlayerEnt = FindPlayer(WorldRef)) {
        const auto* Char = WorldRef.TryGet<physics::CharacterControllerComponent>(*PlayerEnt);
        const auto* Transform = WorldRef.TryGet<world::TransformComponent>(*PlayerEnt);
        if (Char != nullptr && Transform != nullptr) {
            Player = {
                {"name", NameOf(*PlayerEnt)},
                {"position", PositionToJson(Transform->Position)},
                {"movement_state", physics::CharacterMovementStateToString(Char->State)},
                {"grounded", Char->IsGrounded},
                {"horizontal_speed_mps", Char->HorizontalSpeedMps},
            };
        }
    }

    nlohmann::json Goals = nlohmann::json::array();
    bool AllReached = true;
    WorldRef.EachDeterministic<CourseGoalComponent>([&](world::EntityId Ent, const CourseGoalComponent& Goal) {
        if (!Goal.Enabled) {
            return;
        }
        AllReached = AllReached && Goal.Reached;
        Goals.push_back({
            {"name", NameOf(Ent)},
            {"reached", Goal.Reached},
            {"reached_sim_tick", Goal.ReachedSimTick},
        });
    });

    Json["player"] = std::move(Player);
    Json["course_finished"] = !Goals.empty() && AllReached;
    Json["goals"] = std::move(Goals);
    return Json;
}

}  // namespace plana::games::third_person_sample
