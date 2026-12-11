#include "plana/gameplay/PlayerSpawn.h"

#include <format>
#include <utility>

#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

// True when a player controls a character standing within PlayerStartOccupiedRadiusM of Start.
[[nodiscard]] bool IsStartTaken(PlayerStartWorld World, const world::TransformComponent& Start) {
    bool Taken = false;
    World.Each<PlayerComponent>([&](world::EntityId /*Player*/, const PlayerComponent& Player) {
        const auto* const Character = World.TryGet<world::TransformComponent>(World.Resolve(Player.Controlled));
        Taken = Taken ||
            (Character != nullptr && Character->Position.DistanceTo(Start.Position) < PlayerStartOccupiedRadiusM);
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

world::EntityId JoinPlayer(world::World& TargetWorld, u32 Slot) {
    PLANA_VERIFY(Slot < MaxPlayerSlots, "JoinPlayer: slot {} is below MaxPlayerSlots", Slot);
    world::EntityId Existing{};
    TargetWorld.Each<PlayerComponent>([&](world::EntityId Entity, const PlayerComponent& Player) {
        if (!Existing.IsValid() && Player.Slot == Slot) {
            Existing = Entity;
        }
    });
    if (Existing.IsValid()) {
        return Existing;
    }
    // The slot names the Player's Uuid, so every run, replay and peer gives a slot's Player the same one.
    const world::EntityId Entity = TargetWorld.SpawnAtRuntime(
        std::format("PlayerSlot{}", Slot),
        core::Uuid::FromName(std::format("plana://player_slot/{}", Slot))
    );
    PLANA_VERIFY(Entity.IsValid(), "JoinPlayer: another entity holds player slot {}'s Uuid", Slot);
    if (!Entity.IsValid()) {
        return Entity;
    }
    TargetWorld.AddOrReplace<PlayerComponent>(Entity) = PlayerComponent{.Slot = Slot};
    auto* Joined = TargetWorld.TryGetResource<JoinedPlayers>();
    if (Joined == nullptr) {
        TargetWorld.SetResource(JoinedPlayers{});
        Joined = TargetWorld.TryGetResource<JoinedPlayers>();
    }
    Joined->Players.push_back(TargetWorld.MakeRef(Entity));
    return Entity;
}

core::Result<void> AddPlayerJoinSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem({.Name = "gameplay.end_player_joins", .Stage = world::SystemStage::Input}, &EndPlayerJoins)
    );
}

}  // namespace plana::gameplay
