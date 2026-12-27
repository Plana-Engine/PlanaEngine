#pragma once

#include <vector>

#include "plana/core/BitStream.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {

// The machine that hosts a multiplayer game. A game nobody else joined is hosted here too.
inline constexpr u32 HostPeer = 0;

// Every machine of a multiplayer game has the entity, and sees the fields that are marked core::Replicated. While a
// multiplayer game runs, the engine adds it to whatever has such a field or moves by itself.
struct ReplicatedComponent {
    // The machine that steers the entity and so decides its FieldDecider::Owner fields. The host changes it.
    u32 OwnerPeer = HostPeer;
    // On a machine that joined: a rule here despawned it, which waits for the host.
    bool DespawnedHere = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The host-decided fields of an entity as they were when it was despawned, so that the others see what ended it.
struct LastValues {
    struct Value {
        const core::FieldDescriptor* Field = nullptr;
        core::BitWriter Bits;
    };
    core::Uuid Entity{};
    std::vector<Value> Values;
};

}  // namespace plana::world
