#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/games/third_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::third_person_sample {

namespace {

using CourseGoalWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, CourseGoalComponent, physics::SensorEnteredMessage>,
    world::Writes<CourseRunnerComponent>>;

void RecordFinishedRunners(CourseGoalWorld& WorldRef) {
    for (const physics::SensorEnteredMessage& Entered : WorldRef.ReadMessages<physics::SensorEnteredMessage>()) {
        const world::EntityId GoalEntity = WorldRef.Resolve(Entered.Sensor);
        auto* Runner = WorldRef.TryGet<CourseRunnerComponent>(Entered.Other);
        const auto* Goal = WorldRef.TryGet<CourseGoalComponent>(GoalEntity);
        if (Runner == nullptr || Goal == nullptr || !Runner->Enabled || !Goal->Enabled || Runner->Finished) {
            continue;
        }
        Runner->Finished = true;
        Runner->FinishedSimTick = WorldRef.GetResource<world::FixedTime>().Tick;
        Runner->FinishedGoal = WorldRef.MakeRef(GoalEntity);
    }
}

using SpawnPlayersWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent>>;

void SpawnPlayer(SpawnPlayersWorld& WorldRef, gameplay::PlayerComponent& Player) {
    Player.Controlled = gameplay::SpawnAtPlayerStart(WorldRef, prefabs::PlayerMannequin());
}

using FallDespawnWorld = gameplay::GameWorld<
    world::Reads<FallRespawnComponent, world::TransformComponent, gameplay::PlayerComponent>,
    world::Writes<FallRespawnPendingComponent>>;

void DespawnFallenCharacters(FallDespawnWorld& WorldRef) {
    WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId PlayerEntity,
                                                 const gameplay::PlayerComponent& Player) {
        const world::EntityId Character = WorldRef.Resolve(Player.Controlled);
        const auto* const Fall = WorldRef.TryGet<FallRespawnComponent>(Character);
        const auto* const Transform = WorldRef.TryGet<world::TransformComponent>(Character);
        if (Fall != nullptr && Transform != nullptr && Transform->Position.Y < Fall->MinHeightM) {
            WorldRef.GetCommands().Despawn(Character);
            WorldRef.GetCommands().Insert(PlayerEntity, FallRespawnPendingComponent{});
        }
    });
}

using FallRespawnWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent, FallRespawnPendingComponent>>;

void RespawnFallenPlayers(FallRespawnWorld& WorldRef) {
    WorldRef.Each<gameplay::PlayerComponent, FallRespawnPendingComponent>(
        [&](world::EntityId PlayerEntity, gameplay::PlayerComponent& Player, FallRespawnPendingComponent& /*Pending*/) {
            Player.Controlled = gameplay::SpawnAtPlayerStart(WorldRef, prefabs::PlayerMannequin());
            WorldRef.GetCommands().Remove<FallRespawnPendingComponent>(PlayerEntity);
        }
    );
}

}  // namespace

const core::TypeDescriptor& FallRespawnComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FallRespawnComponent>(
            "FallRespawn",
            "Third-person sample: a player's character below MinHeightM (off the course) starts again at a "
            "PlayerStart."
        )
            .Field("MinHeightM", &FallRespawnComponent::MinHeightM)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FallRespawnPendingComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FallRespawnPendingComponent>(
            "FallRespawnPending",
            "Third-person sample: a player whose fallen character was despawned gets a new one at a PlayerStart."
        )
            .Build();
    return Descriptor;
}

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
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseRunnerComponent>(
            "CourseRunner",
            "Third-person sample course runner: a character that keeps its own course result (finished, when, where)."
        )
            .Field("Enabled", &CourseRunnerComponent::Enabled)
            .Field("Finished", &CourseRunnerComponent::Finished)
            .ReadOnly()
            .Field("FinishedSimTick", &CourseRunnerComponent::FinishedSimTick)
            .ReadOnly()
            .Field("FinishedGoal", &CourseRunnerComponent::FinishedGoal)
            .ReadOnly()
            .Build();
    return Descriptor;
}

void ThirdPersonSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<CourseGoalComponent>();
    Components.RegisterComponent<CourseRunnerComponent>();
    Components.RegisterComponent<FallRespawnComponent>();
    Components.RegisterComponent<FallRespawnPendingComponent>();
}

void ThirdPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddOnPlayerJoined({.Name = "third_person_sample.spawn_players"}, SpawnPlayer);
    Systems.Add(
        {.Name = "third_person_sample.fall_despawn", .Stage = world::SystemStage::Input},
        DespawnFallenCharacters
    );
    Systems.Add(
        {.Name = "third_person_sample.fall_respawn", .Stage = world::SystemStage::PrePhysics},
        RespawnFallenPlayers
    );

    Systems.Add(
        {.Name = "third_person_sample.player_character_input", .Stage = world::SystemStage::Input},
        gameplay::ApplyPlayerCharacterInput
    );

    Systems.Add(
        {.Name = "third_person_sample.course_goal", .Stage = world::SystemStage::PostPhysics},
        RecordFinishedRunners
    );
}

}  // namespace plana::games::third_person_sample
