#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include "plana/core/Assert.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::world {
class World;
}

namespace plana::gameplay {

inline constexpr u32 MaxPlayerSlots = 4;

struct GameplayWriteKey;

struct PlayerComponent {
    u32 Slot = 0;
    world::EntityRef Controlled{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PlayerRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = PlayerComponent;

    // From the join until the game's player-joined systems ran. On the player, so a Fast Restart before the first tick
    // keeps the join waiting.
    bool Joining = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void BeginPlayerJoin(world::World& TargetWorld, world::EntityId Player);

struct PlayerInputs {
    static constexpr std::string_view ResourceName = "PlayerInputs";

    std::array<platform::ResolvedInputActions, MaxPlayerSlots> Slots{};

    [[nodiscard]] const platform::ResolvedInputActions& ForPlayer(const PlayerComponent& Player) const noexcept {
        PLANA_VERIFY(Player.Slot < MaxPlayerSlots, "Player.Slot is below MaxPlayerSlots");
        return Slots[std::min(Player.Slot, MaxPlayerSlots - 1)];
    }
};

void RegisterPlayerComponents(world::World& TargetWorld);

template <typename SourceType>
[[nodiscard]] world::EntityId FindControllingPlayer(const SourceType& SourceWorld, world::EntityId Entity) {
    world::EntityId Found{};
    if (!Entity.IsValid()) {
        return Found;
    }
    SourceWorld.template Each<PlayerComponent>([&](world::EntityId PlayerEntity, const PlayerComponent& Player) {
        if (!Found.IsValid() && SourceWorld.Resolve(Player.Controlled) == Entity) {
            Found = PlayerEntity;
        }
    });
    return Found;
}

}  // namespace plana::gameplay
