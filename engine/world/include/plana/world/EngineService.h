#pragma once

#include <concepts>
#include <string_view>
#include <type_traits>

namespace plana::world {

// An engine object a system calls (PhysicsWorld, AudioEngine, ParticleSimulation): it declares
//   static constexpr std::string_view ServiceName = "PhysicsWorld";
// The runtime that owns it puts it in the World (World::SetService), and a system reaches it only by declaring it in
// its view's Reads<> (const, queries) or Writes<> (calls that change it) and calling GetResource. A service is not
// game state: it is not reflected, saved, hashed, inspected or rewound, and what it keeps per entity is only a cache
// it can rebuild from components (AGENTS.md rule `ecs-state-placement`).
template <typename ServiceType>
concept EngineService = std::is_class_v<ServiceType> && requires {
    { ServiceType::ServiceName } -> std::convertible_to<std::string_view>;
};

}  // namespace plana::world
