#include "plana/gameplay/PlayerSpawn.h"

#include <utility>

#include "GameplayWriteKey.h"
#include "PlayerStartDebugDraw.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

// Of a player who joined in this tick, the character is still a queued spawn.
[[nodiscard]] std::optional<core::WorldPosition64> FindCharacterPosition(
    const PlayerStartWorld& World,
    const PlayerComponent& Player
) {
    if (const auto* const Character = World.TryGet<world::TransformComponent>(Player.Controlled)) {
        return Character->Position;
    }
    const world::PrefabSpawnOptions* const Spawn = World.GetCommands().FindPendingSpawn(Player.Controlled);
    return Spawn != nullptr ? std::optional(Spawn->Position) : std::nullopt;
}

[[nodiscard]] bool IsStartTaken(PlayerStartWorld World, const world::TransformComponent& Start) {
    bool Taken = false;
    World.Each<PlayerComponent>([&](world::EntityId, const PlayerComponent& Player) {
        const std::optional<core::WorldPosition64> Character = FindCharacterPosition(World, Player);
        Taken = Taken || (Character && Character->DistanceTo(Start.Position) < PlayerStartOccupiedRadiusM);
    });
    return Taken;
}

using EndPlayerJoinsWorld = world::SystemWorld<world::Reads<>, world::Writes<PlayerRuntimeComponent>>;

void EndPlayerJoins(EndPlayerJoinsWorld& World) {
    World.Each<PlayerRuntimeComponent>([](world::EntityId, PlayerRuntimeComponent& Player) {
        Player.Joining = false;
    });
}

}  // namespace

const core::TypeDescriptor& PlayerStartComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PlayerStartComponent>(
            "A place a joining player's character may start: this entity's position and facing (-Z)."
        )
            .Requires<world::TransformComponent>()
            .MarkRootOnly()
            .Build();
    return Descriptor;
}

std::optional<world::EntityId> FindPlayerStart(PlayerStartWorld World) {
    if (!World.Find<PlayerStartComponent>().IsValid()) {
        return std::nullopt;
    }
    const world::EntityId Found = World.Find<PlayerStartComponent, world::TransformComponent>(
        [&](world::EntityId, const PlayerStartComponent&, const world::TransformComponent& Transform) {
            return !IsStartTaken(World, Transform);
        }
    );
    if (!Found.IsValid()) {
        PLANA_LOG_ERROR("No PlayerStart for a player: every PlayerStart of scene '{}' is taken", World.GetSceneName());
        PLANA_ASSERT(false, "every PlayerStart of scene '{}' has a player's character on it", World.GetSceneName());
        return std::nullopt;
    }
    return Found;
}

world::EntityRef SpawnAtPlayerStart(PlayerStartWorld World, const core::PrefabPath& Prefab) {
    const std::optional<world::EntityId> Start = FindPlayerStart(World);
    if (!Start) {
        return world::EntityRef{};
    }
    const auto& Place = World.Get<world::TransformComponent>(*Start);
    return World.GetCommands().SpawnPrefab(
        Prefab,
        world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation}
    );
}

core::Result<void> AddPlayerJoinSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "gameplay.end_player_joins", .Stage = world::SystemStage::Input},
            &EndPlayerJoins,
            GameplayWrite
        ),
        world::MakeSystem(
            {.Name = "gameplay.player_start_debug_draw",
             .Stage = world::SystemStage::Extract,
             .After = {"gameplay.locomotion_debug_draw"},
             .Before = {"render_extract.extract"}},
            &EmitPlayerStartDebugDraw
        ),
    });
}

}  // namespace plana::gameplay
