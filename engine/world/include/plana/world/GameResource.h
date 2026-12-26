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

// A game resource starts from its defaults in every scene. One whose type says
//     static constexpr bool KeepsAcrossScenes = true;
// keeps its values when the game loads a scene (a best score, the character picked in the menu). Stop, a new start of
// the game and a scene opened by a tool still reset it, and loading a save brings back the saved values.
template <typename ResourceType>
[[nodiscard]] consteval bool ResourceKeepsAcrossScenes() {
    if constexpr (requires { ResourceType::KeepsAcrossScenes; }) {
        return ResourceType::KeepsAcrossScenes;
    } else {
        return false;
    }
}

using GameResourceSetter = std::function<void(World&)>;

struct GameResourceSlot {
    std::type_index Type;
    const core::TypeDescriptor* Descriptor = nullptr;
    std::function<const void*(const World&)> Find;
    std::function<void*(World&)> FindToEdit;
    std::function<void(World&)> Reset;
    bool KeepsAcrossScenes = false;
    std::function<GameResourceSetter(const World&)> Copy;
    std::function<core::Result<GameResourceSetter>(const core::Json&, core::FieldFilter)> Read;
};

}  // namespace plana::world
