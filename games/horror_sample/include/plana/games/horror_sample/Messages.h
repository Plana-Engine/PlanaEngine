#pragma once

// What happens in a round, as game messages (plana/world/Message.h): the system that sees it writes one, and every
// system that cares reads it (the chaser coming, the round ending, and later sounds, the UI and saves) without the
// writer knowing them.

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/world/EntityRef.h"
#include "plana/world/Message.h"

namespace plana::gameplay {
class GameComponentRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// Character picked up the key Key (horror_sample.pick_up_keys).
struct KeyPickedUpMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Character{};
    core::StringId Key{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Character read the memo Memo (horror_sample.read_memos); FirstTime is false when it had read it before.
struct MemoReadMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Character{};
    core::StringId Memo{};
    bool FirstTime = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The chaser's body Chaser caught the player character Character (horror_sample.catch).
struct PlayerCaughtMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Chaser{};
    world::EntityRef Character{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The player character Character came into an exit zone (horror_sample.reach_exit).
struct PlayerEscapedMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Character{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The closed door Door, which the chaser may open, stands in the way of the chaser's body Chaser
// (horror_sample.chaser_opens_doors);
// horror_sample.use_doors opens it.
struct DoorBlocksChaserMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Chaser{};
    world::EntityRef Door{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterMessages(gameplay::GameComponentRegistrar& Components);

}  // namespace plana::games::horror_sample
