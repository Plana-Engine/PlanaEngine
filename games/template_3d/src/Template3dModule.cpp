#include "plana/games/template_3d/Template3dModule.h"

#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/games/template_3d/Prefabs.h"
#include "plana/world/Components.h"

namespace plana::games::template_3d {

namespace {

using SpawnPlayersWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent>>;

void SpawnPlayer(SpawnPlayersWorld& World, gameplay::PlayerComponent& Player) {
    Player.Controlled = gameplay::SpawnAtPlayerStart(World, prefabs::PlayerCharacter());
}

}  // namespace

void Template3dModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddOnPlayerJoined({.Name = "template_3d.spawn_player"}, SpawnPlayer);
    Systems.Add(
        {.Name = "template_3d.apply_player_character_input",
         .Stage = world::SystemStage::Input,
         .After = {"template_3d.spawn_player"}},
        gameplay::ApplyPlayerCharacterInput
    );
}

}  // namespace plana::games::template_3d
