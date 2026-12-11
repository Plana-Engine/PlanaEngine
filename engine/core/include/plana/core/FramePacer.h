#pragma once

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::core {

// Turns the measured time between frames into the time a vsynced window should advance per frame.
//
// With FIFO vsync every frame stays on screen for one refresh, but the frame loop blocks in bursts: measured frame
// times alternate like 6 ms / 27 ms on a 60 Hz display with 60 Hz ticks. Fed straight into the fixed stepper, that runs
// 0 ticks, then 2, so the display shows the same pose twice and then skips one. The pacer hands out the average frame
// time instead, or a whole number of fixed ticks when the display refreshes at (nearly) that rate, and pays the
// difference to real time back one whole tick at a time once it has built up. Total time handed out therefore follows
// real time.
class FramePacer {
public:
    explicit FramePacer(f64 InTickSec = DefaultFixedTickSec) noexcept;

    void Reset() noexcept;

    // Call once per frame with the measured frame time; returns the seconds to advance.
    f64 Advance(f64 MeasuredSec) noexcept;

private:
    f64 TickSec = DefaultFixedTickSec;
    f64 AverageSec = 0.0;  // Smoothed measured frame time.
    u32 AveragedFrames = 0;
    f64 OwedSec = 0.0;  // Measured minus handed-out time.
    f64 SmoothedOwedSec = 0.0;
};

}  // namespace plana::core
