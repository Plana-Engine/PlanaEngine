#pragma once

// Per-tick input of a play session for input replay (agent replay_save / replay_play): what every fixed tick's
// systems read from input (the resolved actions, axes, move vector and look delta) and the game time it advanced.
// Consecutive ticks with the same input and time are stored once with a count, in memory and in the file.
// File format and replay rules: ARCHITECTURE 3.6 (Input Replay).

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"

namespace plana::runtime {

class InputTickLog {
public:
    InputTickLog() = default;

    // Turns -0 into +0 in the move vector, look delta and axes. The file's JSON numbers cannot keep the sign of zero,
    // so the runtime applies this to every live tick before systems read it, and a replay hands them the same bits.
    static void ClearNegativeZeros(platform::ResolvedInputActions& Actions) noexcept;

    // Drops every tick and stops accepting more once MaxTicks are stored (0 = no limit).
    void Reset(u64 MaxTicks);
    // Adds one tick; false (nothing stored) once the log holds MaxTicks.
    [[nodiscard]] bool Append(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);

    [[nodiscard]] u64 GetTickCount() const noexcept {
        return TickCount;
    }
    [[nodiscard]] bool IsFull() const noexcept {
        return MaxTickCount != 0 && TickCount >= MaxTickCount;
    }

    // Writes tick Index (0 = first) into OutActions (KnownNames is left as it is) and OutSimDeltaSec.
    void ReadTick(u64 Index, platform::ResolvedInputActions& OutActions, f64& OutSimDeltaSec) const;

    // The file's "ticks" array: one object per run of equal ticks, {"count", "sim_delta_sec" (left out when it equals
    // DefaultSimDeltaSec), "context" (left out for "Default"), "ui_overlay", "move", "look", "down", "pressed",
    // "axes"}; empty and zero values are left out.
    [[nodiscard]] core::Json ToJson(f64 DefaultSimDeltaSec) const;
    // Replaces the log with a "ticks" array; unknown keys and wrong types fail with the entry's index.
    [[nodiscard]] core::Result<void> FromJson(const core::Json& Ticks, f64 DefaultSimDeltaSec);

private:
    struct Run {
        u64 FirstTick = 0;
        u64 Count = 0;
        f64 SimDeltaSec = 0.0;
        core::Vec2 MoveVector{0.0f, 0.0f};
        core::Vec2 LookDelta{0.0f, 0.0f};
        u32 Context = 0;
        bool UiOverlayActive = false;
        // Ranges of NameList (held and pressed action names) and AxisList.
        u32 FirstDown = 0;
        u32 DownCount = 0;
        u32 FirstPressed = 0;
        u32 PressedCount = 0;
        u32 FirstAxis = 0;
        u32 AxisCount = 0;
    };

    [[nodiscard]] u32 InternName(const std::string& Name);
    // Fills the Pending* lists and PendingRun (without ranges) from one tick, names sorted by index.
    void StagePending(const platform::ResolvedInputActions& Actions, f64 SimDeltaSec);
    [[nodiscard]] bool PendingEqualsLastRun() const;
    void PushPendingRun(u64 Count);

    std::vector<std::string> Names;
    std::unordered_map<std::string, u32> NameIndices;
    std::vector<Run> Runs;
    std::vector<u32> NameList;
    std::vector<std::pair<u32, f32>> AxisList;
    u64 TickCount = 0;
    u64 MaxTickCount = 0;

    // Scratch for Append, kept to avoid allocating every tick.
    Run PendingRun{};
    std::vector<u32> PendingDown;
    std::vector<u32> PendingPressed;
    std::vector<std::pair<u32, f32>> PendingAxes;
};

}  // namespace plana::runtime
