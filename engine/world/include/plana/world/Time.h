#pragma once

// The two clocks a system reads, as World resources (World::SetResource) the runtime sets before the stages run.
// They are the only source of time for engine and game systems: no system takes a delta as an argument, keeps its own
// copy of the step, or reads a clock of its own.

#include <string_view>

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

// The fixed tick being simulated (stages Input..StateTransition). Set before each tick's first stage.
struct FixedTime {
    static constexpr std::string_view ResourceName = "FixedTime";
    // The runtime's clock: no system writes it (AGENTS.md rule `write-owner`).
    using WriteKey = runtime::RuntimeWriteKey;

    // Number of this tick, counted from 0 since the runtime started.
    u64 Tick = 0;
    // The fixed step, unscaled (RuntimeConfig::GetFixedTimestepSec).
    f64 StepSec = core::DefaultFixedTickSec;
    // Simulated seconds this tick advances: StepSec * Speed. 0 on a paused tick (systems still run, nothing moves).
    f64 DeltaSec = core::DefaultFixedTickSec;
    // Simulation speed of this tick: 0 paused, below 1 slow motion, 1 normal.
    f64 Speed = 1.0;
    // The tick plays at wall-clock speed (not paused, slow, fast forward or replay catch-up): only such ticks are
    // heard.
    bool RealTime = true;
    // Headless deterministic clock: every frame advances a fixed time (one tick, or RuntimeConfig::
    // DeterministicFrameDeltaSec) and assets load synchronously, so runs repeat exactly.
    bool Deterministic = false;
    // The tick is paused by the game's own state (gameplay::GameStateResource::PausedStates) and not by tools: the
    // game systems of that state (GameSystemRegistrar::AddInState) run on it, so a pause menu can end the pause.
    bool PausedByGame = false;

    [[nodiscard]] bool IsPaused() const noexcept {
        return !(DeltaSec > 0.0);
    }

    // Paused from outside the game (DevTools, an agent, a speed of 0): no game logic runs, its flow state included.
    [[nodiscard]] bool IsPausedByTools() const noexcept {
        return IsPaused() && !PausedByGame;
    }
};

// The rendered frame (stage FrameUpdate). Set before FrameUpdate runs.
struct FrameTime {
    static constexpr std::string_view ResourceName = "FrameTime";
    // The runtime's clock: no system writes it (AGENTS.md rule `write-owner`).
    using WriteKey = runtime::RuntimeWriteKey;

    // Number of this rendered frame.
    u64 Frame = 0;
    // Wall seconds since the previous frame (paced; the fixed step on the deterministic clock).
    f64 DeltaSec = 0.0;
    // Game seconds this frame shows: DeltaSec at the play speed, 0 while paused (the stepped ticks' time when single
    // stepping). Visual-only motion between ticks (particles) advances by this.
    f64 GameDeltaSec = 0.0;
    // Where this frame falls between the previous fixed tick (0) and the latest one (1): render extraction draws
    // GlobalTransforms and the camera blended from GlobalTransformRuntimeComponent by it. 1 (the latest tick
    // as is) while paused, during a replay, and on the deterministic clock with one tick per frame, and for a capture
    // of the latest tick (Runtime::BuildWorldRenderScene).
    f64 InterpolationAlpha = 1.0;
    // RuntimeStats::SimTicksExecuted: the tick the world state this frame draws is from.
    u64 LatestTick = 0;
    // A tick has moved game time since the scene was loaded (or the game paused it itself). False while a scene waits
    // for its first Play, as DevTools opens and stops scenes: what only an editor shows (PlayerStarts) is drawn then.
    bool SceneStarted = false;
};

}  // namespace plana::world
