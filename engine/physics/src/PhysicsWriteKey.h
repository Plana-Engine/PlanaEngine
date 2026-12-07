#pragma once

namespace plana::physics {

// The key World asks for before it hands out a writable CharacterControllerRuntimeComponent or RagdollRuntimeComponent
// (AGENTS.md rule `write-owner`). Only engine/physics/src includes this header, so other
// modules read physics simulation state and command it with requests (CharacterJumpRequest, ...).
struct PhysicsWriteKey {};
inline constexpr PhysicsWriteKey PhysicsWrite{};

}  // namespace plana::physics
