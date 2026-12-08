#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include <array>
#include <nlohmann/json.hpp>
#include <span>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/gameplay/GameInspect.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::third_person_sample {

namespace {

using CourseGoalWorld = gameplay::
    GameWorld<gameplay::Reads<CourseGoalComponent, physics::CollisionMessage>, gameplay::Writes<CourseRunnerComponent>>;

// Records the first goal each runner enters. Goals are trigger volumes, so the physics step reports an overlap event
// when a runner's character enters one; no goal geometry is computed here.
void RecordFinishedRunners(CourseGoalWorld& WorldRef) {
    const std::span<const physics::CollisionMessage> Contacts = WorldRef.ReadMessages<physics::CollisionMessage>();
    for (const physics::CollisionMessage& Contact : Contacts) {
        if (!Contact.IsTriggerOverlap) {
            continue;
        }
        const std::array<std::pair<world::EntityId, world::EntityId>, 2> RunnerGoalPairs{{
            {Contact.EntityA, Contact.EntityB},
            {Contact.EntityB, Contact.EntityA},
        }};
        for (const auto& [RunnerEntity, GoalEntity] : RunnerGoalPairs) {
            auto* Runner = WorldRef.TryGet<CourseRunnerComponent>(RunnerEntity);
            const auto* Goal = WorldRef.TryGet<CourseGoalComponent>(GoalEntity);
            if (Runner == nullptr || Goal == nullptr || !Runner->Enabled || !Goal->Enabled || Runner->Finished) {
                continue;
            }
            Runner->Finished = true;
            Runner->FinishedSimTick = WorldRef.Time().Tick;
            Runner->FinishedGoal = WorldRef.MakeRef(GoalEntity);
        }
    }
}

}  // namespace

const core::TypeDescriptor& CourseGoalComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseGoalComponent>(
            "CourseGoal",
            "Third-person sample course goal: the entity's trigger Collider is the area a runner must enter."
        )
            .Field("Enabled", &CourseGoalComponent::Enabled)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CourseRunnerComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseRunnerComponent>(
            "CourseRunner",
            "Third-person sample course runner: a character that keeps its own course result (finished, when, where)."
        )
            .Field("Enabled", &CourseRunnerComponent::Enabled)
            .Field("Finished", &CourseRunnerComponent::Finished, TelemetryFlags)
            .Field("FinishedSimTick", &CourseRunnerComponent::FinishedSimTick, TelemetryFlags)
            .Field("FinishedGoal", &CourseRunnerComponent::FinishedGoal, TelemetryFlags)
            .Build();
    return Descriptor;
}

void ThirdPersonSampleModule::OnRegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<CourseGoalComponent>();
    TargetWorld.RegisterComponent<CourseRunnerComponent>();
}

bool ThirdPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) {
    // Input: the player's keyboard and pad drive the player character.
    gameplay::GameSystemDescription PlayerInput{};
    PlayerInput.Name = "third_person_sample.player_character_input";
    PlayerInput.Stage = gameplay::GameSystemStage::Input;
    if (!Systems.Add<gameplay::PlayerCharacterInputWorld>(
            std::move(PlayerInput),
            gameplay::ApplyPlayerCharacterInput,
            OutError
        )) {
        return false;
    }

    // PostPhysics: reads the trigger overlaps of the physics step that just ran.
    gameplay::GameSystemDescription Description{};
    Description.Name = "third_person_sample.course_goal";
    Description.Stage = gameplay::GameSystemStage::PostPhysics;
    return Systems.Add<CourseGoalWorld>(std::move(Description), RecordFinishedRunners, OutError);
}

nlohmann::json ThirdPersonSampleModule::Inspect(const world::World& WorldRef) const {
    nlohmann::json Json = nlohmann::json::object();

    nlohmann::json Runners = nlohmann::json::array();
    WorldRef.EachDeterministic<CourseRunnerComponent, physics::CharacterControllerComponent, world::TransformComponent>(
        [&](world::EntityId Entity,
            const CourseRunnerComponent& Runner,
            const physics::CharacterControllerComponent& /*Character*/,
            const world::TransformComponent& Transform) {
            if (!Runner.Enabled) {
                return;
            }
            const auto* CharacterRun = WorldRef.TryGet<physics::CharacterControllerRuntimeComponent>(Entity);
            const physics::CharacterControllerRuntimeComponent NoRuntime{};
            const physics::CharacterControllerRuntimeComponent& Movement =
                (CharacterRun != nullptr) ? *CharacterRun : NoRuntime;
            Runners.push_back({
                {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
                {"player_controlled", WorldRef.TryGet<gameplay::PlayerCharacterControlComponent>(Entity) != nullptr},
                {"position", gameplay::WorldPositionToJson(Transform.Position)},
                {"movement_state", core::EnumName(Movement.State)},
                {"grounded", Movement.IsGrounded},
                {"finished", Runner.Finished},
                {"finished_sim_tick", Runner.Finished ? nlohmann::json(Runner.FinishedSimTick) : nlohmann::json()},
                {"finished_goal", gameplay::EntityNameOrEmpty(WorldRef, WorldRef.Resolve(Runner.FinishedGoal))},
            });
        }
    );

    nlohmann::json Goals = nlohmann::json::array();
    WorldRef.EachDeterministic<CourseGoalComponent>([&](world::EntityId Entity, const CourseGoalComponent& Goal) {
        if (Goal.Enabled) {
            Goals.push_back(gameplay::EntityNameOrEmpty(WorldRef, Entity));
        }
    });

    Json["runners"] = std::move(Runners);
    Json["goals"] = std::move(Goals);
    return Json;
}

}  // namespace plana::games::third_person_sample
