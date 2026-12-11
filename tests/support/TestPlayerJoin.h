#pragma once

#include <catch2/catch_test_macros.hpp>

#include "plana/runtime/Runtime.h"

namespace plana::test {

// Runs one tick while paused, so the player that joined when the scene loaded gets its character (the game's
// AddOnPlayerJoined systems, which run on paused ticks) before simulation time moves. Call it right after
// Runtime::Initialize or a scene load in tests that look the character up by name.
inline void StepJoinTick(runtime::Runtime& Engine) {
    const bool WasPaused = Engine.IsSimulationPaused();
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrame());
    Engine.SetSimulationPaused(WasPaused);
}

}  // namespace plana::test
