#pragma once

// Where players come from (like Unreal's PlayerStart). A scene holds no Player: when a scene is ready the engine joins
// this machine's player (slot 0; only the engine joins players), and a game gives the joined player a character in a
// system it adds with GameSystemRegistrar::AddOnPlayerJoined. Camera rigs follow the character their player slot
// controls, so the game only spawns and writes Player.Controlled:
//   using SpawnPlayersWorld = GameWorld<
//       world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
//       world::Writes<gameplay::PlayerComponent>>;
//   void SpawnPlayer(SpawnPlayersWorld& World, gameplay::PlayerComponent& Player) {
//       Player.Controlled = gameplay::SpawnAtPlayerStart(World, prefabs::Hero());
//   }
// A game that picks its own place (a checkpoint, a team base) spawns with GetCommands().SpawnPrefab and writes
// Player.Controlled the same way.

#include <optional>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/gameplay/Player.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"

namespace plana::gameplay {

struct PlayerStartComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct JoinedPlayers {
    static constexpr std::string_view ResourceName = "JoinedPlayers";

    std::vector<world::EntityRef> Players;
};

inline constexpr f64 PlayerStartOccupiedRadiusM = 1.0;

using PlayerStartWorld =
    world::SystemWorld<world::Reads<PlayerStartComponent, world::TransformComponent, PlayerComponent>, world::Writes<>>;

// The first free PlayerStart in entity order: free while no player's character (a Player's Controlled) stands within
// PlayerStartOccupiedRadiusM of it; none when there is no free start, and then the player gets no character (there is
// no fallback place). A scene without any PlayerStart is a scene where players control nothing (a dance stage, a
// look-dev scene), so that case is silent; every start taken is a scene or game bug, logged and failing an assert in
// builds with asserts. A despawned character frees its start once the despawn is applied (the next sync point), not
// in the tick that despawns it.
[[nodiscard]] std::optional<world::EntityId> FindPlayerStart(PlayerStartWorld World);

// Spawns Prefab at the first free PlayerStart (FindPlayerStart), facing the way it faces; an unset ref when there is
// none, so the player controls nothing.
[[nodiscard]] world::EntityRef SpawnAtPlayerStart(PlayerStartWorld World, const core::PrefabPath& Prefab);

[[nodiscard]] core::Result<void> AddPlayerJoinSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
