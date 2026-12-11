#pragma once

#include <concepts>
#include <functional>
#include <string_view>
#include <typeindex>

#include "plana/core/Reflection.h"

namespace plana::world {

class World;

// Game-wide simulation state that belongs to no entity (keys found, a chaser's alert level, the current objective):
// one value per type per World, registered by the game module and reached by game systems only through
// gameplay::GameWorld Reads<R>/Writes<R> (ARCHITECTURE.md 3.5). It is reflected, so Inspect, fingerprints, saves and
// rewinds see it by name, and World::Clear (scene load) puts it back to its default value like entities.
//   struct CollectedKeysResource {
//       static constexpr std::string_view ResourceName = "CollectedKeys";
//       u32 Count = 0;
//       static const core::TypeDescriptor& DescribeType();  // TypeBuilder<CollectedKeysResource>("CollectedKeys", ...)
//   };
//   void MyGameModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
//   Components.RegisterGameResource<CollectedKeysResource>(); }
// ResourceName and the reflected type name are the same string (RegisterGameResource asserts it).
template <typename ResourceType>
concept GameResource = std::is_class_v<ResourceType> && std::default_initializable<ResourceType> &&
    std::copyable<ResourceType> && requires {
        { ResourceType::ResourceName } -> std::convertible_to<std::string_view>;
        { ResourceType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// One registered game resource: its reflection and how to reach or reset its value in a World.
struct GameResourceSlot {
    std::type_index Type;
    const core::TypeDescriptor* Descriptor = nullptr;
    std::function<const void*(const World&)> Find;
    std::function<void(World&)> Reset;
};

}  // namespace plana::world
