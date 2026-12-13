#pragma once

// Messages: things that happened during this fixed tick, written by one system and read by any number of later
// systems (Bevy's Message). Commands go the other way as requests (World::SendRequest: one system takes each type,
// in the same queue type as messages),
// lasting state is a component field, and a message is neither: a contact, a footstep notify, a hit.
//
// A message type is reflected plain data that marks itself a message; entities in it are EntityRefs:
//   struct CollisionMessage {
//       using IsMessage = std::true_type;
//       world::EntityRef EntityA{};
//       ...
//       [[nodiscard]] static const core::TypeDescriptor& DescribeType();
//   };
// Writers declare it in Writes, readers in Reads (world::Access). Every reader runs after every writer in the tick's
// fixed order (SystemScheduler::Build rejects a reader placed before a writer), so each reader sees each message
// exactly once, in the tick it happened. Messages are cleared when the next fixed tick starts.
// The writing module registers the type before anything writes it (World::RegisterMessage; World::WriteMessage asserts
// it), so agents read and write it by name (World::ReadMessagesJson); a reader resolves its EntityRefs
// (World::Resolve), since a message an agent wrote carries only the Uuid.
//
// A game's own message (a key picked up, the player caught) marks itself with world::GameMessageTag instead:
//   struct KeyPickedUpMessage {
//       using IsMessage = world::GameMessageTag;
//       ...
//   };
// The game registers it (gameplay::GameComponentRegistrar::RegisterGameMessage) and only game messages go in a game
// system's Writes<>; engine messages are written by their module alone, and games read them.

#include <concepts>
#include <type_traits>

#include "plana/core/Reflection.h"

namespace plana::world {

// What a game's message type names as its IsMessage (see above); engine messages name std::true_type.
struct GameMessageTag {};

template <typename MessageType>
concept ReflectableMessage =
    std::is_class_v<MessageType> && !std::is_const_v<MessageType> && std::default_initializable<MessageType> &&
    std::movable<MessageType> && std::copy_constructible<MessageType> && requires {
        typename MessageType::IsMessage;
        { MessageType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// A message a game defines, writes and registers (see above).
template <typename MessageType>
concept GameMessage = ReflectableMessage<MessageType> && std::same_as<typename MessageType::IsMessage, GameMessageTag>;

}  // namespace plana::world
