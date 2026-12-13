#pragma once

namespace plana::character {

// The key World asks for before it hands out a writable LocomotionInputRuntimeComponent or
// FootPlacementRuntimeComponent (AGENTS.md rule `write-owner`). Only engine/character/src (and the tests) include this
// header: the character systems, which join animation and physics, are the only writers of what they compute.
struct CharacterWriteKey {};
inline constexpr CharacterWriteKey CharacterWrite{};

}  // namespace plana::character
