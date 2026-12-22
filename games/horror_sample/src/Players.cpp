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

void SpawnPlayer(SpawnPlayersWorld& World, gameplay::PlayerComponent& Player) {
    Player.Controlled = gameplay::SpawnAtPlayerStart(World, prefabs::HorrorCharacter());
}

}  // namespace

void RegisterPlayerSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddOnPlayerJoined({.Name = "horror_sample.spawn_player"}, SpawnPlayer);

    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.apply_player_character_input",
         .Stage = world::SystemStage::Input,
         .After = {"horror_sample.spawn_player"}},
        gameplay::ApplyPlayerCharacterInput
    );
}

}  // namespace plana::games::horror_sample
