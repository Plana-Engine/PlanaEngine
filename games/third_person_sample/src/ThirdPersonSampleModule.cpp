#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/games/third_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::third_person_sample {

namespace {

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
            "Third-person sample: a player's character below MinHeightM (off the level) starts again at a "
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

void ThirdPersonSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<FallRespawnComponent>();
    Components.RegisterComponent<FallRespawnPendingComponent>();
}

void ThirdPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddOnPlayerJoined({.Name = "third_person_sample.spawn_player"}, SpawnPlayer);
    Systems.Add(
        {.Name = "third_person_sample.despawn_fallen_characters",
         .Stage = world::SystemStage::Input,
         .Machines = world::RunsOn::HostOnly},
        DespawnFallenCharacters
    );
    Systems.Add(
        {.Name = "third_person_sample.respawn_fallen_players",
         .Stage = world::SystemStage::PrePhysics,
         .Machines = world::RunsOn::HostOnly},
        RespawnFallenPlayers
    );

    Systems.Add(
        {.Name = "third_person_sample.apply_player_character_input", .Stage = world::SystemStage::Input},
        gameplay::ApplyPlayerCharacterInput
    );
}

}  // namespace plana::games::third_person_sample
