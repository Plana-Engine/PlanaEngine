#pragma once

#include <catch2/catch_test_macros.hpp>

#include "plana/runtime/Runtime.h"

namespace plana::test {

// Runs the first tick of a scene, in which the player that joined when the scene loaded gets its character (the game's
// AddOnPlayerJoined systems, which do not run on paused ticks). Call it right after Runtime::Initialize or a scene load
// in tests that look the character up by name.
inline void StepJoinTick(runtime::Runtime& Engine) {
    REQUIRE_FALSE(Engine.IsSimulationPaused());
    REQUIRE(Engine.StepFrame());
}

}  // namespace plana::test
