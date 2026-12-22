#pragma once

#include "plana/core/Types.h"

namespace plana::runtime {

struct JobPoolSizes {
    u32 FrameWorkers = 1;
    u32 BackgroundWorkers = 1;
};

[[nodiscard]] JobPoolSizes ChooseJobPoolSizes(u32 HardwareThreads, u32 RequestedFrameWorkers) noexcept;

}  // namespace plana::runtime
