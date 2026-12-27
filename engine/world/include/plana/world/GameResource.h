#pragma once

#include <concepts>
#include <functional>
#include <type_traits>
#include <typeindex>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::world {

class World;

// What a game resource does when the game loads a scene: Reset starts it from its defaults again, Keep leaves its
// values (a best score, the character picked in the menu). Stop, a new start of the game and a scene opened by a tool
// reset both, and loading a save brings back the saved values.
enum class SceneLoad : u8 {
    Reset,
    Keep,
};

template <typename ResourceType>
concept GameResource = std::is_class_v<ResourceType> && std::default_initializable<ResourceType> &&
    std::copyable<ResourceType> && requires {
        { ResourceType::OnSceneLoad } -> std::same_as<const SceneLoad&>;
        { ResourceType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// Written by the engine; games only read it.
template <typename ResourceType>
concept EngineResource = std::is_class_v<ResourceType> && requires { requires ResourceType::IsEngineResource; };

template <typename ResourceType>
concept WorldResource = GameResource<ResourceType> || EngineResource<ResourceType>;

using GameResourceSetter = std::function<void(World&)>;

struct GameResourceSlot {
    std::type_index Type;
    const core::TypeDescriptor* Descriptor = nullptr;
    std::function<const void*(const World&)> Find;
    std::function<void*(World&)> FindToEdit;
    std::function<void(World&)> Reset;
    SceneLoad OnSceneLoad = SceneLoad::Reset;
    std::function<GameResourceSetter(const World&)> Copy;
    std::function<core::Result<GameResourceSetter>(const core::Json&, core::FieldFilter)> Read;
};

}  // namespace plana::world
