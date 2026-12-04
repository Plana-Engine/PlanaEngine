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
            world::EntityId Entity,
            const physics::CharacterControllerComponent& Character,
            const world::TransformComponent&
        ) {
            if (!Player.has_value() && Character.Enabled && Character.PlayerControlled) {
                Player = Entity;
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
    gameplay::GameSystemDescription Description{};
    Description.Name = "third_person_sample.course_goal";
    Description.Stage = gameplay::GameSystemStage::PostPhysics;
    Description.Reads = {"CharacterController", "Transform"};
    Description.Writes = {"CourseGoal"};
    Description.Run = CheckCourseGoals;
    return Systems.Add(std::move(Description), OutError);
}

nlohmann::json ThirdPersonSampleModule::Inspect(const gameplay::GameModuleContext& Context) const {
    nlohmann::json Json = nlohmann::json::object();
    if (Context.ActiveWorld == nullptr) {
        return Json;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const auto NameOf = [&WorldRef](world::EntityId Entity) {
        const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Entity);
        return EntityName != nullptr ? EntityName->Name : std::string{};
    };

    nlohmann::json Player = nullptr;
    if (const std::optional<world::EntityId> PlayerEntity = FindPlayer(WorldRef)) {
        const auto* Character = WorldRef.TryGet<physics::CharacterControllerComponent>(*PlayerEntity);
        const auto* Transform = WorldRef.TryGet<world::TransformComponent>(*PlayerEntity);
        if (Character != nullptr && Transform != nullptr) {
            Player = {
                {"name", NameOf(*PlayerEntity)},
                {"position", PositionToJson(Transform->Position)},
                {"movement_state", physics::CharacterMovementStateToString(Character->State)},
                {"grounded", Character->IsGrounded},
                {"horizontal_speed_mps", Character->HorizontalSpeedMps},
            };
        }
    }

    nlohmann::json Goals = nlohmann::json::array();
    bool AllReached = true;
    WorldRef.EachDeterministic<CourseGoalComponent>([&](world::EntityId Entity, const CourseGoalComponent& Goal) {
        if (!Goal.Enabled) {
            return;
        }
        AllReached = AllReached && Goal.Reached;
        Goals.push_back({
            {"name", NameOf(Entity)},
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
