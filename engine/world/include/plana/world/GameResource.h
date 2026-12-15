#pragma once

#include <concepts>
#include <functional>
#include <string_view>
#include <typeindex>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"

namespace plana::world {

class World;

template <typename ResourceType>
concept GameResource = std::is_class_v<ResourceType> && std::default_initializable<ResourceType> &&
    std::copyable<ResourceType> && requires {
        { ResourceType::ResourceName } -> std::convertible_to<std::string_view>;
        { ResourceType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

using GameResourceSetter = std::function<void(World&)>;

struct GameResourceSlot {
    std::type_index Type;
    const core::TypeDescriptor* Descriptor = nullptr;
    std::function<const void*(const World&)> Find;
    std::function<void(World&)> Reset;
    std::function<core::Result<GameResourceSetter>(const core::Json&, core::FieldFilter)> Read;
};

}  // namespace plana::world
