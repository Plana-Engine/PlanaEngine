#pragma once

#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::devtools {

// The Performance window: recent frame times as a graph, the clicked (or slowest) frame broken down into stages and
// systems, the systems with the most total time and the GPU time per render pass. It reads the same records as the
// agent tool perf_inspect (runtime::FrameHistory, the system timings), so a person and an agent see the same numbers.
class PerformancePanel {
public:
    void Draw(const runtime::Runtime& Engine, bool* Open);

private:
    // FrameSample::FrameIndex of the frame picked in the graph; 0 shows the slowest recent frame.
    u64 PickedFrame = 0;
};

}  // namespace plana::devtools
