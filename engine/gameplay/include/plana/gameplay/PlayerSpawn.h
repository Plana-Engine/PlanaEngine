#pragma once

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

[[nodiscard]] std::optional<world::EntityId> FindPlayerStart(PlayerStartWorld World);

[[nodiscard]] world::EntityRef SpawnAtPlayerStart(PlayerStartWorld World, const core::PrefabPath& Prefab);

[[nodiscard]] core::Result<void> AddPlayerJoinSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
