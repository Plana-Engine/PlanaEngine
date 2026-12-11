#include "plana/gameplay/PlayerSpawn.h"

#include <format>
#include <utility>

#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

// True when a player controls a character standing within PlayerStartOccupiedRadiusM of Start; a character whose
// despawn is queued already stands nowhere, so a character can be replaced on the start it stands on.
[[nodiscard]] bool IsStartTaken(PlayerStartWorld World, const world::TransformComponent& Start) {
    bool Taken = false;
    World.Each<PlayerComponent>([&](world::EntityId /*Player*/, const PlayerComponent& Player) {
        const world::EntityId CharacterEntity = World.Resolve(Player.Controlled);
        const auto* const Character = World.TryGet<world::TransformComponent>(CharacterEntity);
        Taken = Taken ||
            (Character != nullptr && !World.GetCommands().IsDespawnQueued(CharacterEntity) &&
             Character->Position.DistanceTo(Start.Position) < PlayerStartOccupiedRadiusM);
    });
    return Taken;
}

// Logs FindPlayerStart's failure and fails an assert in builds with asserts; returns it unchanged.
[[nodiscard]] core::Result<world::EntityId> ReportStartFailure(core::Result<world::EntityId> Failed) {
    PLANA_LOG_ERROR(Gameplay, "No PlayerStart for a player: {}", Failed.error().Message);
    PLANA_ASSERT(false, "no PlayerStart for a player: {}", Failed.error().Message);
    return Failed;
}

using EndPlayerJoinsWorld = world::SystemWorld<world::Reads<>, world::Writes<JoinedPlayers>>;

void EndPlayerJoins(EndPlayerJoinsWorld& World) {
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

core::Result<world::EntityId> FindPlayerStart(PlayerStartWorld World) {
    world::EntityId Found{};
    bool AnyStart = false;
    World.Each<PlayerStartComponent, world::TransformComponent>(
        [&](world::EntityId Start, const PlayerStartComponent& /*Marker*/, const world::TransformComponent& Transform) {
            AnyStart = true;
            if (!Found.IsValid() && !IsStartTaken(World, Transform)) {
                Found = Start;
            }
        }
    );
    if (!AnyStart) {
        return ReportStartFailure(
            core::Fail(core::ErrorCode::NotFound, std::format("scene '{}' has no PlayerStart", World.GetSceneName()))
        );
    }
    if (!Found.IsValid()) {
        return ReportStartFailure(
            core::Fail(
                core::ErrorCode::NotFound,
                std::format("every PlayerStart of scene '{}' has a player's character on it", World.GetSceneName())
            )
        );
    }
    return Found;
}

core::Result<void> AddPlayerJoinSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem({.Name = "gameplay.end_player_joins", .Stage = world::SystemStage::Input}, &EndPlayerJoins)
    );
}

}  // namespace plana::gameplay
