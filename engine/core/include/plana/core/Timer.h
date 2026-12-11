#pragma once

#include <chrono>

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::core {

class Timer {
public:
    using Clock = std::chrono::steady_clock;

    Timer() noexcept;

    void Reset() noexcept;
    f64 LapSec() noexcept;

    [[nodiscard]] f64 ElapsedSec() const noexcept;
    [[nodiscard]] f64 ElapsedMs() const noexcept;

private:
    Clock::time_point StartTime;
};

struct FixedStepResult {
    u32 Ticks = 0;
    f64 Alpha = 0.0;
    // Time this Advance threw away because more than MaxTicksPerFrame ticks were owed: the simulation fell behind the
    // wall clock by this much (it plays slower than real time while this keeps happening).
    f64 DroppedSec = 0.0;
};

class FixedTimestepStepper {
public:
    explicit FixedTimestepStepper(f64 InStepSec = DefaultFixedTickSec, u32 InMaxTicksPerFrame = 8) noexcept;

    void Reset() noexcept;

    FixedStepResult Advance(f64 FrameDeltaSec) noexcept;

    [[nodiscard]] u64 GetTotalTicks() const noexcept {
        return TotalTicks;
    }

private:
    f64 StepSec = DefaultFixedTickSec;
    f64 AccumulatorSec = 0.0;
    u64 TotalTicks = 0;
    u32 MaxTicksPerFrame = 8;
};

}  // namespace plana::core
