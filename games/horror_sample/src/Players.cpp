#include "plana/games/horror_sample/Players.h"

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Prefabs.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using SpawnPlayersWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent>>;

void SpawnPlayer(SpawnPlayersWorld& WorldRef, gameplay::PlayerComponent& Player) {
    Player.Controlled = gameplay::SpawnAtPlayerStart(WorldRef, prefabs::HorrorCharacter());
}

}  // namespace

void RegisterPlayerSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddOnPlayerJoined({.Name = "horror_sample.spawn_players"}, SpawnPlayer);

    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.player_character_input", .Stage = world::SystemStage::Input},
        gameplay::ApplyPlayerCharacterInput
    );
}

}  // namespace plana::games::horror_sample
