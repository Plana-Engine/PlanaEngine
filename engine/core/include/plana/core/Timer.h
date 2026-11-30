#pragma once

#include <chrono>

#include "plana/core/Types.h"

namespace plana::core {

class Timer {
public:
    using Clock = std::chrono::steady_clock;

    Timer() noexcept;

    void Reset() noexcept;
    f64 LapSeconds() noexcept;

    [[nodiscard]] f64 ElapsedSeconds() const noexcept;
    [[nodiscard]] f64 ElapsedMillis() const noexcept;
    [[nodiscard]] f64 ElapsedMicros() const noexcept;
    [[nodiscard]] u64 ElapsedNanos() const noexcept;

private:
    Clock::time_point StartTime;
};

struct FixedStepResult {
    u32 Ticks = 0;
    f64 Alpha = 0.0;
};

class FixedTimestepStepper {
public:
    explicit FixedTimestepStepper(f64 InStepSeconds = 1.0 / 60.0, u32 InMaxTicksPerFrame = 8) noexcept;

    void Reset() noexcept;
    void SetStepSeconds(f64 InStepSeconds) noexcept;

    FixedStepResult Advance(f64 FrameDeltaSeconds) noexcept;

    [[nodiscard]] f64 GetStepSeconds() const noexcept {
        return StepSeconds;
    }
    [[nodiscard]] f64 GetAccumulatorSeconds() const noexcept {
        return AccumulatorSeconds;
    }
    [[nodiscard]] u64 GetTotalTicks() const noexcept {
        return TotalTicks;
    }
    [[nodiscard]] u32 GetMaxTicksPerFrame() const noexcept {
        return MaxTicksPerFrame;
    }

private:
    f64 StepSeconds = 1.0 / 60.0;
    f64 AccumulatorSeconds = 0.0;
    u64 TotalTicks = 0;
    u32 MaxTicksPerFrame = 8;
};

}  // namespace plana::core
