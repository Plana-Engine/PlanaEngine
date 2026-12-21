#pragma once

// Per-tick input of a play session for input replay (agent replay_save / replay_play): what every fixed tick's
// systems read from input (the resolved actions, axes, move vector and look delta) and the game time it advanced.
// Consecutive ticks with the same input and time are stored once with a count, in memory and in the file.
// File format and replay rules: ARCHITECTURE 3.7 (Input Replay).

#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"

namespace plana::runtime {

// A stretch of game time an input was held: an action down, or "move" while the move vector is not zero. A pressed
// action is an instant (StartSec == EndSec).
struct InputActionSpan {
    core::StringId Action;
    f64 StartSec = 0.0;
    f64 EndSec = 0.0;
};

class InputTickLog {
public:
    InputTickLog() = default;

    static void ClearNegativeZeros(platform::ResolvedInputActions& Actions) noexcept;

    void Reset(u64 MaxTicks);
    [[nodiscard]] bool Append(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);

    [[nodiscard]] u64 GetTickCount() const noexcept {
        return TickCount;
    }
    [[nodiscard]] bool IsFull() const noexcept {
        return MaxTickCount != 0 && TickCount >= MaxTickCount;
    }

    void ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const;
    // Game time the first Ticks ticks advance.
    [[nodiscard]] f64 GetSimTimeSec(u64 Ticks) const noexcept;
    // How many leading ticks advance SimTimeSec of game time; paused ticks right after that moment are not counted.
    // Every tick when the log holds less time.
    [[nodiscard]] u64 CountTicksForSimTime(f64 SimTimeSec) const noexcept;
    // When each action was held or pressed, in game time, in the order the stretches start.
    [[nodiscard]] std::vector<InputActionSpan> ListActionSpans() const;

    [[nodiscard]] core::Json ToJson(f64 DefaultSimDeltaSec) const;
    [[nodiscard]] core::Result<void> FromJson(const core::Json& Ticks, f64 DefaultSimDeltaSec);

private:
    struct Run {
        u64 FirstTick = 0;
        u64 Count = 0;
        f64 SimDeltaSec = 0.0;
        core::Vec2 MoveVector{0.0f, 0.0f};
        core::Vec2 LookDelta{0.0f, 0.0f};
        core::StringId Context;
        bool UiOverlayActive = false;
        u32 FirstDown = 0;
        u32 DownCount = 0;
        u32 FirstPressed = 0;
        u32 PressedCount = 0;
        u32 FirstAxis = 0;
        u32 AxisCount = 0;
    };

    void StagePending(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);
    [[nodiscard]] bool PendingEqualsLastRun() const;
    void PushPendingRun(u64 Count);

    std::vector<Run> Runs;
    std::vector<core::StringId> NameList;
    std::vector<std::pair<core::StringId, f32>> AxisList;
    u64 TickCount = 0;
    u64 MaxTickCount = 0;

    Run PendingRun{};
    std::vector<core::StringId> PendingDown;
    std::vector<core::StringId> PendingPressed;
    std::vector<std::pair<core::StringId, f32>> PendingAxes;
};

}  // namespace plana::runtime
