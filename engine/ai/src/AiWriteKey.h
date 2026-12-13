#pragma once

namespace plana::ai {

// The key a system view asks for before it writes a NavigationAgentRuntimeComponent (AGENTS.md rule `write-owner`).
// Only engine/ai/src (and the ai tests) include this header, so other modules read an agent's state and command it with
// NavigationMoveRequest and NavigationStopRequest.
struct AiWriteKey {};
inline constexpr AiWriteKey AiWrite{};

}  // namespace plana::ai
