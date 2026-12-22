#pragma once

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

    void Reset(u64 MaxTicks);
    [[nodiscard]] bool Append(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);
    // Drops every tick from Ticks on, as if the log had stopped there.
    void KeepFirst(u64 Ticks);

    [[nodiscard]] u64 GetTickCount() const noexcept {
        return TickCount;
    }
    [[nodiscard]] bool IsFull() const noexcept {
        return MaxTickCount != 0 && TickCount >= MaxTickCount;
    }

    void ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const;
    [[nodiscard]] f64 GetSimTimeSec(u64 Ticks) const noexcept;
    [[nodiscard]] u64 CountTicksForSimTime(f64 SimTimeSec) const noexcept;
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
