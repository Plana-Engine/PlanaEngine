#pragma once

// Messages: things that happened during this fixed tick, written by one system and read by any number of later
// systems (Bevy's Message). Commands go the other way as requests (World::SendRequest: one system takes each type,
// in the same queue type as messages),
// lasting state is a component field, and a message is neither: a contact, a footstep notify, a hit.
//
// A message type names itself and is plain data:
//   struct CollisionMessage { static constexpr std::string_view MessageName = "CollisionMessage"; ... };
// Writers declare it in Writes, readers in Reads (world::Access). Every reader runs after every writer in the tick's
// fixed order (SystemScheduler::Build rejects a reader placed before a writer), so each reader sees each message
// exactly once, in the tick it happened. Messages are cleared when the next fixed tick starts.

#include <concepts>
#include <string_view>

namespace plana::world {

template <typename MessageType>
concept NamedMessage = std::movable<MessageType> && std::copy_constructible<MessageType> && requires {
    { MessageType::MessageName } -> std::convertible_to<std::string_view>;
};

}  // namespace plana::world
