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

struct KeyPickedUpMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Character{};
    core::StringId Key{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MemoReadMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Character{};
    core::StringId Memo{};
    bool FirstTime = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PlayerCaughtMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Chaser{};
    world::EntityRef Character{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PlayerEscapedMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Character{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DoorBlocksChaserMessage {
    using IsMessage = world::GameMessageTag;

    world::EntityRef Chaser{};
    world::EntityRef Door{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterMessages(gameplay::GameComponentRegistrar& Components);

}  // namespace plana::games::horror_sample
