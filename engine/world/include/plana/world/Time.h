#pragma once

#include <string_view>

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

enum class TimePause : u8 {
    None,
    // DeltaSec is 0, but real time goes on at Speed: the UI and its sounds play.
    ByGame,
    ByTools,
    // The simulation is paused, and DeltaSec and Speed are those of the cutscene that plays as a preview: only what a
    // cutscene moves (its clock, sound and animation) follows them.
    SequencePreview,
};

struct FixedTime {
    static constexpr std::string_view ResourceName = "FixedTime";
    using WriteKey = runtime::RuntimeWriteKey;

    u64 Tick = 0;
    f64 StepSec = core::DefaultFixedTickSec;
    f32 DeltaSec = static_cast<f32>(core::DefaultFixedTickSec);
    f64 Speed = 1.0;
    bool RealTime = true;
    bool Deterministic = false;
    TimePause Pause = TimePause::None;
    // The game has run in this scene, or a tool held it only later.
    bool SceneStarted = false;

    [[nodiscard]] bool IsPaused() const noexcept {
        return Pause != TimePause::None;
    }

    [[nodiscard]] bool IsPausedByGame() const noexcept {
        return Pause == TimePause::ByGame;
    }

    // Until time first moves, a system shows the authored start values and goes on reading them: a person still edits.
    [[nodiscard]] bool HasTimeMoved() const noexcept {
        return SceneStarted || DeltaSec > 0.0f;
    }

    [[nodiscard]] bool IsPausedByTools() const noexcept {
        return IsPaused() && !IsPausedByGame();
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
