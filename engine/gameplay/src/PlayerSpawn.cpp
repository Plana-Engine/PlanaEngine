#include "plana/gameplay/PlayerSpawn.h"

#include <utility>

#include "PlayerStartDebugDraw.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

[[nodiscard]] bool IsStartTaken(PlayerStartWorld World, const world::TransformComponent& Start) {
    bool Taken = false;
    World.Each<PlayerComponent>([&](world::EntityId /*Player*/, const PlayerComponent& Player) {
        const auto* const Character = World.TryGet<world::TransformComponent>(Player.Controlled);
        Taken = Taken ||
            (Character != nullptr && Character->Position.DistanceTo(Start.Position) < PlayerStartOccupiedRadiusM);
    });
    return Taken;
}

using EndPlayerJoinsWorld = world::SystemWorld<world::Reads<world::FixedTime>, world::Writes<JoinedPlayers>>;

void EndPlayerJoins(EndPlayerJoinsWorld& World) {
    if (World.GetResource<world::FixedTime>().IsPaused()) {
        return;
    }
    if (auto* const Joined = World.TryGetResource<JoinedPlayers>()) {
        Joined->Players.clear();
    }
}

}  // namespace

const core::TypeDescriptor& PlayerStartComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PlayerStartComponent>(
            "PlayerStart",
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
    const world::EntityId Found =
        World.Find<PlayerStartComponent, world::TransformComponent>([&](world::EntityId /*Start*/,
                                                                        const PlayerStartComponent& /*Marker*/,
                                                                        const world::TransformComponent& Transform) {
            return !IsStartTaken(World, Transform);
        });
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
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "gameplay.end_player_joins", .Stage = world::SystemStage::Input},
                &EndPlayerJoins
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.player_start_debug_draw", .Stage = world::SystemStage::Extract},
            &EmitPlayerStartDebugDraw
        )
    );
}

}  // namespace plana::gameplay
