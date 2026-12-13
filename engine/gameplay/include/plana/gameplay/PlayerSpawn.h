#pragma once

// Where players come from (like Unreal's PlayerStart). A scene holds no Player: when a scene is ready the engine joins
// this machine's player (slot 0; only the engine joins players), and a game gives the joined player a character in a
// system it adds with GameSystemRegistrar::AddOnPlayerJoined. Spawning is the one prefab spawn every game uses, and
// control is the game writing Player.Controlled:
//   using SpawnPlayersWorld = GameWorld<
//       world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
//       world::Writes<gameplay::PlayerComponent>>;
//   void SpawnPlayer(SpawnPlayersWorld& World, gameplay::PlayerComponent& Player) {
//       const std::optional<world::EntityId> Start = gameplay::FindPlayerStart(World);
//       if (!Start) {
//           return;  // No free start: the player controls nothing.
//       }
//       const auto& Place = *World.TryGet<world::TransformComponent>(*Start);
//       Player.Controlled = World.GetCommands().SpawnPrefab(
//           prefabs::Hero(), {.Position = Place.Position, .Rotation = Place.Rotation});
//   }

#include <optional>
#include <string_view>
#include <vector>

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

// A place a joining player's character may start: its Transform's position and facing (the entity faces local -Z).
// No fields; FindPlayerStart picks among them.
struct PlayerStartComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The players that joined and whose AddOnPlayerJoined systems have not run yet: the engine adds this machine's player
// when a scene is ready (later a network join too); gameplay.end_player_joins empties it at the start of the next
// moving tick's Input stage, right after the game's joined systems. On paused ticks the players wait here.
struct JoinedPlayers {
    // Name when declared as a World resource in a system's access.
    static constexpr std::string_view ResourceName = "JoinedPlayers";

    std::vector<world::EntityRef> Players;
};

// A PlayerStart is taken while a player's character stands within this distance of it, about two human capsule
// diameters, so two joining players never start inside each other.
inline constexpr f64 PlayerStartOccupiedRadiusM = 1.0;

// What FindPlayerStart reads: the starts, where entities are, and which characters players control.
using PlayerStartWorld =
    world::SystemWorld<world::Reads<PlayerStartComponent, world::TransformComponent, PlayerComponent>, world::Writes<>>;

// The first free PlayerStart in entity order: free while no player's character (a Player's Controlled) stands within
// PlayerStartOccupiedRadiusM of it; none when there is no free start, and then the player gets no character (there is
// no fallback place). A scene without any PlayerStart is a scene where players control nothing (a dance stage, a
// look-dev scene), so that case is silent; every start taken is a scene or game bug, logged and failing an assert in
// builds with asserts. A despawned character frees its start once the despawn is applied (the next sync point), not
// in the tick that despawns it.
[[nodiscard]] std::optional<world::EntityId> FindPlayerStart(PlayerStartWorld World);

// gameplay.end_player_joins (Input stage): empties JoinedPlayers after the game's AddOnPlayerJoined systems.
// gameplay.player_start_debug_draw (Extract), with world::DebugDrawParams::PlayerStarts on and until the scene first
// plays: each PlayerStart as the capsule of a character standing there (a CharacterController's default size) and an
// arrow toward its facing.
[[nodiscard]] core::Result<void> AddPlayerJoinSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
