#pragma once

// A tick of animation for tests with a World and an AnimationEngine but no Runtime: the Animation stage runs on a
// SystemScheduler with the systems and the order the runtime uses, so a test sees what the game does.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>
#include <vector>

#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"
#include "plana/world/WorldSystems.h"

namespace plana::test {

// Runs the Animation stage once, DeltaSec of game time long (0: a frame without a tick, which only refreshes the
// poses). Assets load synchronously.
inline void RunAnimationTick(
    anim::AnimationEngine& Animation,
    world::World& World,
    asset::AssetManager& Assets,
    core::JobSystem& Jobs,
    f32 DeltaSec
) {
    World.SetService(Assets);
    World.SetService(Jobs);
    world::SystemScheduler Systems;
    REQUIRE(world::AddWorldSystems(Systems));
    REQUIRE(anim::AddAnimationSystems(Systems, World, Animation));
    std::vector<std::string> Order;
    Order.reserve(anim::AnimationStageOrder.size() + 1);
    for (const anim::AnimationStageSystem& Stage : anim::AnimationStageOrder) {
        Order.emplace_back(Stage.SystemName);
    }
    Order.emplace_back("world.sync_animated_transforms");
    Systems.SetEngineOrder(std::move(Order));
    World.SetResource(world::FixedTime{.DeltaSec = static_cast<f64>(DeltaSec), .Deterministic = true});
    world::SystemContext Context{.TargetWorld = &World, .Stage = world::SystemStage::Animation};
    REQUIRE(Systems.RunStage(world::SystemStage::Animation, Context));
}

}  // namespace plana::test
