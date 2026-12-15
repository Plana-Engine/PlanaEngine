#pragma once

#include <catch2/catch_test_macros.hpp>

#include "plana/runtime/Runtime.h"

namespace plana::test {

inline void StepJoinTick(runtime::Runtime& Engine) {
    REQUIRE_FALSE(Engine.IsSimulationPaused());
    REQUIRE(Engine.StepFrame());
}

}  // namespace plana::test
