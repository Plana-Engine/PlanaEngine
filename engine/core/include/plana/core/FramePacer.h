#pragma once

#include "plana/core/EngineRates.h"
#include "plana/core/Types.h"

namespace plana::core {

class FramePacer {
public:
    explicit FramePacer(f64 InTickSec = DefaultFixedTickSec) noexcept;

    void Reset() noexcept;

    f64 Advance(f64 MeasuredSec) noexcept;

private:
    f64 TickSec = DefaultFixedTickSec;
    f64 AverageSec = 0.0;  // Smoothed measured frame time.
    u32 AveragedFrames = 0;
    f64 OwedSec = 0.0;  // Measured minus handed-out time.
    f64 SmoothedOwedSec = 0.0;
};

}  // namespace plana::core
