#pragma once

#include <concepts>
#include <type_traits>

#include "plana/core/Reflection.h"

namespace plana::world {

struct GameMessageTag {};

template <typename MessageType>
concept ReflectableMessage =
    std::is_class_v<MessageType> && !std::is_const_v<MessageType> && std::default_initializable<MessageType> &&
    std::movable<MessageType> && std::copy_constructible<MessageType> && requires {
        typename MessageType::IsMessage;
        { MessageType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

template <typename MessageType>
concept GameMessage = ReflectableMessage<MessageType> && std::same_as<typename MessageType::IsMessage, GameMessageTag>;

}  // namespace plana::world
