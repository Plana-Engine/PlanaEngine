#pragma once

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::world {

// The machine that hosts a multiplayer game. A game nobody else joined is hosted here too.
inline constexpr u32 HostPeer = 0;

// Every machine of a multiplayer game has the entity, and sees the fields that are marked core::Replicated.
struct ReplicatedComponent {
    // The machine that steers the entity and so decides its FieldDecider::Owner fields. The host changes it.
    u32 OwnerPeer = HostPeer;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Another machine moves it; here it only follows.
template <typename SourceType>
[[nodiscard]] bool IsSteeredElsewhere(const SourceType& Source, EntityId Entity) {
    const auto* const Shared = Source.template TryGet<ReplicatedComponent>(Entity);
    return Shared != nullptr && Shared->OwnerPeer != Source.GetLocalPeer();
}

}  // namespace plana::world
