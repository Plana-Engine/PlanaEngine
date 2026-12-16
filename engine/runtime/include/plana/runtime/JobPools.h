#pragma once

// How Runtime splits the cores between its two job pools: frame work (systems, animation, physics) and asset
// loading. A thread waiting on a pool runs that pool's queued jobs, so a long file decode in the frame pool would
// stall the frame (Bevy's ComputeTaskPool / AsyncComputeTaskPool split).

#include "plana/core/Types.h"

namespace plana::runtime {

struct JobPoolSizes {
    u32 FrameWorkers = 1;
    u32 BackgroundWorkers = 1;
};

// RequestedFrameWorkers is --threads; 0 = the cores left after the main thread and the background workers.
[[nodiscard]] JobPoolSizes ChooseJobPoolSizes(u32 HardwareThreads, u32 RequestedFrameWorkers) noexcept;

}  // namespace plana::runtime
