#include "plana/core/Timer.h"

#include <algorithm>

#include "plana/core/Assert.h"

namespace plana::core {

Timer::Timer() noexcept
    : StartTime(Clock::now()) {}

void Timer::Reset() noexcept {
    StartTime = Clock::now();
}

f64 Timer::LapSeconds() noexcept {
    const auto Now = Clock::now();
    const f64 Elapsed = std::chrono::duration<f64>(Now - StartTime).count();
    StartTime = Now;
    return Elapsed;
}

f64 Timer::ElapsedSeconds() const noexcept {
    return std::chrono::duration<f64>(Clock::now() - StartTime).count();
}

f64 Timer::ElapsedMillis() const noexcept {
    return std::chrono::duration<f64, std::milli>(Clock::now() - StartTime).count();
}

f64 Timer::ElapsedMicros() const noexcept {
    return std::chrono::duration<f64, std::micro>(Clock::now() - StartTime).count();
}

u64 Timer::ElapsedNanos() const noexcept {
    const auto Delta = Clock::now() - StartTime;
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(Delta).count());
}

FixedTimestepStepper::FixedTimestepStepper(f64 InStepSeconds, u32 InMaxTicksPerFrame) noexcept
    : StepSeconds(InStepSeconds > 0.0 ? InStepSeconds : (1.0 / 60.0))
    , MaxTicksPerFrame(std::max(1u, InMaxTicksPerFrame)) {}

void FixedTimestepStepper::Reset() noexcept {
    AccumulatorSeconds = 0.0;
    TotalTicks = 0;
}

void FixedTimestepStepper::SetStepSeconds(f64 InStepSeconds) noexcept {
    PLANA_ASSERT(InStepSeconds > 0.0, "StepSeconds must be positive");
    if (InStepSeconds > 0.0) {
        StepSeconds = InStepSeconds;
    }
}

FixedStepResult FixedTimestepStepper::Advance(f64 FrameDeltaSeconds) noexcept {
    if (FrameDeltaSeconds > 0.0) {
        AccumulatorSeconds += FrameDeltaSeconds;
    }

    const f64 MaxAccumulated = StepSeconds * static_cast<f64>(MaxTicksPerFrame);
    if (AccumulatorSeconds > MaxAccumulated) {
        AccumulatorSeconds = MaxAccumulated;
    }

    u32 Ticks = 0;
    while (AccumulatorSeconds + 1e-12 >= StepSeconds && Ticks < MaxTicksPerFrame) {
        AccumulatorSeconds -= StepSeconds;
        if (AccumulatorSeconds < 0.0) {
            AccumulatorSeconds = 0.0;
        }
        ++Ticks;
        ++TotalTicks;
    }

    const f64 Alpha = std::clamp(AccumulatorSeconds / StepSeconds, 0.0, 1.0);
    return FixedStepResult{.Ticks = Ticks, .Alpha = Alpha};
}

}  // namespace plana::core
