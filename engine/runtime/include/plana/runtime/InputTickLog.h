#pragma once

#include <optional>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"

namespace plana::runtime {

struct InputActionSpan {
    core::StringId Action;
    f64 StartSec = 0.0;
    f64 EndSec = 0.0;
};

class InputTickLog {
public:
    InputTickLog() = default;

    static void ClearNegativeZeros(platform::ResolvedInputActions& Actions) noexcept;

    // Ticks of a pause take no game time and do not count against the limit.
    void Reset(u64 MaxMovingTicks);
    [[nodiscard]] bool Append(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);
    // Drops every tick from Ticks on, as if the log had stopped there.
    void KeepFirst(u64 Ticks);

    [[nodiscard]] u64 GetTickCount() const noexcept {
        return TickCount;
    }
    [[nodiscard]] bool IsFull() const noexcept {
        return MaxMovingTickCount != 0 && MovingTickCount >= MaxMovingTickCount;
    }

    void ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const;
    [[nodiscard]] f64 GetSimTimeSec(u64 Ticks) const noexcept;
    [[nodiscard]] u64 CountTicksForSimTime(f64 SimTimeSec) const noexcept;
    // The ends of the ticks around a time, without the ticks of a paused game, in which no time passes.
    [[nodiscard]] f64 FindPreviousTickSec(f64 SimTimeSec) const noexcept;
    [[nodiscard]] std::optional<f64> FindNextTickSec(f64 SimTimeSec) const noexcept;
    [[nodiscard]] std::vector<InputActionSpan> ListActionSpans() const;

    [[nodiscard]] core::Json ToJson(f64 DefaultSimDeltaSec) const;
    [[nodiscard]] core::Result<void> FromJson(const core::Json& Ticks, f64 DefaultSimDeltaSec);

private:
    struct TickInput {
        f64 SimDeltaSec = 0.0;
        core::Vec2 MoveVector{0.0f, 0.0f};
        core::Vec2 LookDelta{0.0f, 0.0f};
        core::StringId Context;
        bool UiOverlayActive = false;
        bool WindowFocused = true;
        std::vector<core::StringId> Down;
        std::vector<core::StringId> Pressed;
        std::vector<core::StringId> Released;
        std::vector<std::pair<core::StringId, f32>> Axes;
        std::optional<platform::PointerState> Pointer;

        bool operator==(const TickInput&) const = default;
    };
    // Ticks in a row with the same input.
    struct Run {
        TickInput Input;
        u64 FirstTick = 0;
        u64 Count = 0;
    };

    [[nodiscard]] static TickInput MakeTickInput(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);

    std::vector<Run> Runs;
    u64 TickCount = 0;
    u64 MovingTickCount = 0;
    u64 MaxMovingTickCount = 0;
};

}  // namespace plana::runtime
