#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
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

void RecordFinishedRunners(CourseGoalWorld& World) {
    for (const physics::SensorEnteredMessage& Entered : World.ReadMessages<physics::SensorEnteredMessage>()) {
        const world::EntityId GoalEntity = World.Resolve(Entered.Sensor);
        auto* Runner = World.TryGet<CourseRunnerComponent>(Entered.Other);
        const auto* Goal = World.TryGet<CourseGoalComponent>(GoalEntity);
        if (Runner == nullptr || Goal == nullptr || !Runner->Enabled || !Goal->Enabled || Runner->Finished) {
            continue;
        }
        Runner->Finished = true;
        Runner->FinishedSimTick = World.GetResource<world::FixedTime>().Tick;
        Runner->FinishedGoal = World.MakeRef(GoalEntity);
    }
}

using SpawnPlayersWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent>>;

void SpawnPlayer(SpawnPlayersWorld& World, gameplay::PlayerComponent& Player) {
    Player.Controlled = gameplay::SpawnAtPlayerStart(World, prefabs::PlayerMannequin());
}

using FallDespawnWorld = gameplay::GameWorld<
    world::Reads<FallRespawnComponent, world::TransformComponent, gameplay::PlayerComponent>,
    world::Writes<FallRespawnPendingComponent>>;

void DespawnFallenCharacters(FallDespawnWorld& World) {
    World.Each<gameplay::PlayerComponent>([&](world::EntityId PlayerEntity, const gameplay::PlayerComponent& Player) {
        const world::EntityId Character = World.Resolve(Player.Controlled);
        const auto* const Fall = World.TryGet<FallRespawnComponent>(Character);
        const auto* const Transform = World.TryGet<world::TransformComponent>(Character);
        if (Fall != nullptr && Transform != nullptr && Transform->Position.Y < Fall->MinHeightM) {
            World.GetCommands().Despawn(Character);
            World.GetCommands().Insert(PlayerEntity, FallRespawnPendingComponent{});
        }
    });
}

using FallRespawnWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent, FallRespawnPendingComponent>>;

void RespawnFallenPlayers(FallRespawnWorld& World) {
    World.Each<gameplay::PlayerComponent, FallRespawnPendingComponent>(
        [&](world::EntityId PlayerEntity, gameplay::PlayerComponent& Player, FallRespawnPendingComponent& /*Pending*/) {
            Player.Controlled = gameplay::SpawnAtPlayerStart(World, prefabs::PlayerMannequin());
            World.GetCommands().Remove<FallRespawnPendingComponent>(PlayerEntity);
        }
    );
}

}  // namespace

const core::TypeDescriptor& FallRespawnComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FallRespawnComponent>(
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
            "Third-person sample: a player whose fallen character was despawned gets a new one at a PlayerStart."
        )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CourseGoalComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseGoalComponent>(
            "Third-person sample course goal: the entity's trigger Collider is the area a runner must enter."
        )
            .Field("Enabled", &CourseGoalComponent::Enabled)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CourseRunnerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseRunnerComponent>(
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
    Systems.AddOnPlayerJoined({.Name = "third_person_sample.spawn_player"}, SpawnPlayer);
    Systems.Add(
        {.Name = "third_person_sample.despawn_fallen_characters",
         .Stage = world::SystemStage::Input,
         .After = {"runtime.sequences", "third_person_sample.spawn_player"}},
        DespawnFallenCharacters
    );
    Systems.Add(
        {.Name = "third_person_sample.respawn_fallen_players",
         .Stage = world::SystemStage::PrePhysics,
         .After = {"gameplay.kinematic_mover"}},
        RespawnFallenPlayers
    );

    Systems.Add(
        {.Name = "third_person_sample.apply_player_character_input",
         .Stage = world::SystemStage::Input,
         .After = {"third_person_sample.spawn_player"}},
        gameplay::ApplyPlayerCharacterInput
    );

    Systems.Add(
        {.Name = "third_person_sample.record_finished_runners", .Stage = world::SystemStage::PostPhysics},
        RecordFinishedRunners
    );
}

}  // namespace plana::games::third_person_sample
