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

struct FixedTime {
    static constexpr std::string_view ResourceName = "FixedTime";
    using WriteKey = runtime::RuntimeWriteKey;

    u64 Tick = 0;
    f64 StepSec = core::DefaultFixedTickSec;
    // The tick's step times Speed, as f32 like the f32 math that uses it (Unity, Unreal and Bevy do the same).
    // Code that sums time over many ticks or rounds it to whole steps uses StepSec and Speed, which stay f64.
    f32 DeltaSec = static_cast<f32>(core::DefaultFixedTickSec);
    f64 Speed = 1.0;
    bool RealTime = true;
    bool Deterministic = false;
    bool PausedByGame = false;

    [[nodiscard]] bool IsPaused() const noexcept {
        return !(DeltaSec > 0.0f);
    }

    [[nodiscard]] bool IsPausedByTools() const noexcept {
        return IsPaused() && !PausedByGame;
    }
};

struct FrameTime {
    static constexpr std::string_view ResourceName = "FrameTime";
    using WriteKey = runtime::RuntimeWriteKey;

    u64 Frame = 0;
    f64 DeltaSec = 0.0;
    f64 GameDeltaSec = 0.0;
    f64 InterpolationAlpha = 1.0;
    u64 LatestTick = 0;
    bool SceneStarted = false;
};

}  // namespace plana::world
