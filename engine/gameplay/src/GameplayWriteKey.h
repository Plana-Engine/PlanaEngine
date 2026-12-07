#pragma once

namespace plana::gameplay {

// The key World asks for before it hands out a writable ThirdPersonCameraRuntimeComponent (AGENTS.md rule
// `write-owner`). Only engine/gameplay/src includes this header, so the camera rig is the only writer of what it
// computes; games and tools read it.
struct GameplayWriteKey {};
inline constexpr GameplayWriteKey GameplayWrite{};

}  // namespace plana::gameplay
