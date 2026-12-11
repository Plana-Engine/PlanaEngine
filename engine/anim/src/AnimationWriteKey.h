#pragma once

namespace plana::anim {

// The key World asks for before it hands out a writable AnimatorRuntimeComponent (AGENTS.md rule `write-owner`).
// Only engine/anim/src includes this header, so other modules read animation runtime state and command it with
// requests (AnimationActionRequest, AnimationUpperBodyActionRequest, ...).
struct AnimationWriteKey {};
inline constexpr AnimationWriteKey AnimationWrite{};

}  // namespace plana::anim
