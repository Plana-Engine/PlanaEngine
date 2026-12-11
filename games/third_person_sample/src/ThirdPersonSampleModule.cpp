#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include <array>
#include <span>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameInspect.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::third_person_sample {

namespace {

using CourseGoalWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, CourseGoalComponent, physics::CollisionMessage>,
    world::Writes<CourseRunnerComponent>>;

// Records the first goal each runner enters. Goals are trigger volumes, so the physics step reports an overlap event
// when a runner's character enters one; no goal geometry is computed here.
void RecordFinishedRunners(CourseGoalWorld& WorldRef) {
    const std::span<const physics::CollisionMessage> Contacts = WorldRef.ReadMessages<physics::CollisionMessage>();
    for (const physics::CollisionMessage& Contact : Contacts) {
        if (!Contact.IsTriggerOverlap) {
            continue;
        }
        const world::EntityId EntityA = WorldRef.Resolve(Contact.EntityA);
        const world::EntityId EntityB = WorldRef.Resolve(Contact.EntityB);
        const std::array<std::pair<world::EntityId, world::EntityId>, 2> RunnerGoalPairs{{
            {EntityA, EntityB},
            {EntityB, EntityA},
        }};
        for (const auto& [RunnerEntity, GoalEntity] : RunnerGoalPairs) {
            auto* Runner = WorldRef.TryGet<CourseRunnerComponent>(RunnerEntity);
            const auto* Goal = WorldRef.TryGet<CourseGoalComponent>(GoalEntity);
            if (Runner == nullptr || Goal == nullptr || !Runner->Enabled || !Goal->Enabled || Runner->Finished) {
                continue;
            }
            Runner->Finished = true;
            Runner->FinishedSimTick = WorldRef.GetResource<world::FixedTime>().Tick;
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

void ThirdPersonSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<CourseGoalComponent>();
    Components.RegisterComponent<CourseRunnerComponent>();
}

core::Result<void> ThirdPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    // Input: the player's keyboard and pad drive the player character.
    world::SystemPlacement PlayerInput{};
    PlayerInput.Name = "third_person_sample.player_character_input";
    PlayerInput.Stage = world::SystemStage::Input;
    if (core::Result<void> Added = Systems.Add<gameplay::PlayerCharacterInputWorld>(
            std::move(PlayerInput),
            gameplay::ApplyPlayerCharacterInput
        );
        !Added) {
        return Added;
    }

    // PostPhysics: reads the trigger overlaps of the physics step that just ran.
    world::SystemPlacement Description{};
    Description.Name = "third_person_sample.course_goal";
    Description.Stage = world::SystemStage::PostPhysics;
    return Systems.Add<CourseGoalWorld>(std::move(Description), RecordFinishedRunners);
}

core::Json ThirdPersonSampleModule::Inspect(const world::World& WorldRef) const {
    core::Json Json = core::Json::MakeObject();

    core::Json Runners = core::Json::MakeArray();
    WorldRef.Each<CourseRunnerComponent, physics::CharacterControllerComponent, world::TransformComponent>(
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
            Runners.PushBack({
                {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
                {"player_controlled", WorldRef.TryGet<gameplay::PlayerCharacterControlComponent>(Entity) != nullptr},
                {"position", gameplay::WorldPositionToJson(Transform.Position)},
                {"movement_state", core::EnumName(Movement.State)},
                {"grounded", Movement.IsGrounded},
                {"finished", Runner.Finished},
                {"finished_sim_tick", Runner.Finished ? core::Json(Runner.FinishedSimTick) : core::Json()},
                {"finished_goal", gameplay::EntityNameOrEmpty(WorldRef, WorldRef.Resolve(Runner.FinishedGoal))},
            });
        }
    );

    core::Json Goals = core::Json::MakeArray();
    WorldRef.Each<CourseGoalComponent>([&](world::EntityId Entity, const CourseGoalComponent& Goal) {
        if (Goal.Enabled) {
            Goals.PushBack(gameplay::EntityNameOrEmpty(WorldRef, Entity));
        }
    });

    Json["runners"] = std::move(Runners);
    Json["goals"] = std::move(Goals);
    return Json;
}

}  // namespace plana::games::third_person_sample
