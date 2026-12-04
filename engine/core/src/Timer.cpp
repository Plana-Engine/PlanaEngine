#include "plana/core/Timer.h"

#include <algorithm>

#include "plana/core/Assert.h"

namespace plana::core {

Timer::Timer() noexcept
    : StartTime(Clock::now()) {}

void Timer::Reset() noexcept {
    StartTime = Clock::now();
}

f64 Timer::LapSec() noexcept {
    const auto Now = Clock::now();
    const f64 Elapsed = std::chrono::duration<f64>(Now - StartTime).count();
    StartTime = Now;
    return Elapsed;
}

f64 Timer::ElapsedSec() const noexcept {
    return std::chrono::duration<f64>(Clock::now() - StartTime).count();
}

f64 Timer::ElapsedMs() const noexcept {
    return std::chrono::duration<f64, std::milli>(Clock::now() - StartTime).count();
}

f64 Timer::ElapsedMicros() const noexcept {
    return std::chrono::duration<f64, std::micro>(Clock::now() - StartTime).count();
}

u64 Timer::ElapsedNs() const noexcept {
    const auto Delta = Clock::now() - StartTime;
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(Delta).count());
}

FixedTimestepStepper::FixedTimestepStepper(f64 InStepSec, u32 InMaxTicksPerFrame) noexcept
    : StepSec(InStepSec > 0.0 ? InStepSec : (1.0 / 60.0))
    , MaxTicksPerFrame(std::max(1u, InMaxTicksPerFrame)) {}

void FixedTimestepStepper::Reset() noexcept {
    AccumulatorSec = 0.0;
    TotalTicks = 0;
}

void FixedTimestepStepper::SetStepSec(f64 InStepSec) noexcept {
    PLANA_ASSERT(InStepSec > 0.0, "StepSec must be positive");
    if (InStepSec > 0.0) {
        StepSec = InStepSec;
    }
}

FixedStepResult FixedTimestepStepper::Advance(f64 FrameDeltaSec) noexcept {
    if (FrameDeltaSec > 0.0) {
        AccumulatorSec += FrameDeltaSec;
    }

    const f64 MaxAccumulated = StepSec * static_cast<f64>(MaxTicksPerFrame);
    if (AccumulatorSec > MaxAccumulated) {
        AccumulatorSec = MaxAccumulated;
    }

    u32 Ticks = 0;
    while (AccumulatorSec + 1e-12 >= StepSec && Ticks < MaxTicksPerFrame) {
        AccumulatorSec -= StepSec;
        if (AccumulatorSec < 0.0) {
            AccumulatorSec = 0.0;
        }
        ++Ticks;
        ++TotalTicks;
    }

    const f64 Alpha = std::clamp(AccumulatorSec / StepSec, 0.0, 1.0);
    return FixedStepResult{.Ticks = Ticks, .Alpha = Alpha};
}

}  // namespace plana::core
