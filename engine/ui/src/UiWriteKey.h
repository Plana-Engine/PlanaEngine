#pragma once

namespace plana::ui {

// The key the World asks for before it hands out a writable NodeRuntimeComponent (AGENTS.md rule `write-owner`). Only
// engine/ui/src includes this header: ui.layout and ui.stack are its writers.
struct UiWriteKey {};
inline constexpr UiWriteKey UiWrite{};

}  // namespace plana::ui
