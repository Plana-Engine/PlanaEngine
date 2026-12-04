#pragma once

#include <chrono>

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
    [[nodiscard]] f64 ElapsedMicros() const noexcept;
    [[nodiscard]] u64 ElapsedNs() const noexcept;

private:
    Clock::time_point StartTime;
};

struct FixedStepResult {
    u32 Ticks = 0;
    f64 Alpha = 0.0;
};

class FixedTimestepStepper {
public:
    explicit FixedTimestepStepper(f64 InStepSec = 1.0 / 60.0, u32 InMaxTicksPerFrame = 8) noexcept;

    void Reset() noexcept;
    void SetStepSec(f64 InStepSec) noexcept;

    FixedStepResult Advance(f64 FrameDeltaSec) noexcept;

    [[nodiscard]] f64 GetStepSec() const noexcept {
        return StepSec;
    }
    [[nodiscard]] f64 GetAccumulatorSec() const noexcept {
        return AccumulatorSec;
    }
    [[nodiscard]] u64 GetTotalTicks() const noexcept {
        return TotalTicks;
    }
    [[nodiscard]] u32 GetMaxTicksPerFrame() const noexcept {
        return MaxTicksPerFrame;
    }

private:
    f64 StepSec = 1.0 / 60.0;
    f64 AccumulatorSec = 0.0;
    u64 TotalTicks = 0;
    u32 MaxTicksPerFrame = 8;
};

}  // namespace plana::core
