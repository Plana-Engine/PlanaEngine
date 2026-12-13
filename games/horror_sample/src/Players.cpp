#include "plana/games/horror_sample/Players.h"

#include <optional>
#include <utility>

#include "plana/gameplay/CameraRigEngine.h"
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
    world::Writes<gameplay::PlayerComponent, gameplay::FirstPersonCameraComponent>>;

// A joining player gets a horror character at a free PlayerStart, and the scene's camera that rides on nobody yet (it
// carries the flashlight) rides on it; without a free start the player controls nothing.
void SpawnPlayer(SpawnPlayersWorld& WorldRef, gameplay::PlayerComponent& Player) {
    const std::optional<world::EntityId> Start = gameplay::FindPlayerStart(WorldRef);
    if (!Start) {
        return;
    }
    gameplay::FirstPersonCameraComponent* Camera = nullptr;
    WorldRef.Each<gameplay::FirstPersonCameraComponent>([&](world::EntityId /*Entity*/,
                                                            gameplay::FirstPersonCameraComponent& Rig) {
        if (Camera == nullptr && !WorldRef.Resolve(Rig.Target).IsValid()) {
            Camera = &Rig;
        }
    });
    const auto& Place = *WorldRef.TryGet<world::TransformComponent>(*Start);
    const world::EntityRef Character = WorldRef.GetCommands().SpawnPrefab(
        prefabs::HorrorCharacter(),
        world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation}
    );
    // The player and its camera always take the new character together.
    Player.Controlled = Character;
    if (Camera != nullptr) {
        Camera->Target = Character;
    }
}

}  // namespace

core::Result<void> RegisterPlayerSystems(gameplay::GameSystemRegistrar& Systems) {
    // A joining player gets a character first, before the Input systems steer it.
    if (core::Result<void> Added =
            Systems.AddOnPlayerJoined<SpawnPlayersWorld>({.Name = "horror_sample.spawn_players"}, SpawnPlayer);
        !Added) {
        return Added;
    }

    // Input: the player's keyboard and pad drive the player character while the round runs.
    world::SystemPlacement PlayerInput{};
    PlayerInput.Name = "horror_sample.player_character_input";
    PlayerInput.Stage = world::SystemStage::Input;
    return Systems.AddInState<gameplay::PlayerCharacterInputWorld>(
        HorrorState::Playing,
        std::move(PlayerInput),
        gameplay::ApplyPlayerCharacterInput
    );
}

}  // namespace plana::games::horror_sample
