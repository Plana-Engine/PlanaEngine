#include "plana/runtime/JobPools.h"

#include <algorithm>

namespace plana::runtime {

namespace {

// Asset loading gets a quarter of the cores, at least one and at most four.
constexpr u32 CoresPerBackgroundWorker = 4u;
constexpr u32 MaxBackgroundWorkers = 4u;

}  // namespace

JobPoolSizes ChooseJobPoolSizes(u32 HardwareThreads, u32 RequestedFrameWorkers) noexcept {
    const u32 Cores = std::max(HardwareThreads, 1u);
    const u32 Background = std::clamp(Cores / CoresPerBackgroundWorker, 1u, MaxBackgroundWorkers);
    if (RequestedFrameWorkers > 0u) {
        return {.FrameWorkers = RequestedFrameWorkers, .BackgroundWorkers = Background};
    }
    const u32 Reserved = Background + 1u;
    return {.FrameWorkers = Cores > Reserved ? Cores - Reserved : 1u, .BackgroundWorkers = Background};
}

}  // namespace plana::runtime
