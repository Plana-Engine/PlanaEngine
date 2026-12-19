#pragma once

#include <vector>

#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

struct EditorShellResource;

// The Performance page: recent frame times as a bar graph, the clicked (or slowest) frame broken down into stages and
// systems, the systems with the most total time and the GPU time per render pass. It reads the same records as the
// agent tool perf_inspect (runtime::FrameHistory, the system timings), so a person and an agent see the same numbers.
class PerformancePanel {
public:
    static constexpr f32 MinBarPitchPixels = 4.0f;
    static constexpr usize MaxBarCount = 120;

    // Rewrites the page's graph bars (at most what GraphWidthPixels fits, or MaxBarCount before layout) and rows in
    // State.
    void Update(const runtime::Runtime& Engine, f32 GraphWidthPixels, EditorShellResource& State);
    // A clicked bar picks its frame; the page's button shows the slowest frame again.
    void RunAction(const ui::UiRequestedAction& Action);

private:
    // FrameSample::FrameIndex of the frame picked in the graph; 0 shows the slowest recent frame.
    u64 PickedFrame = 0;
    // The frame each bar of the graph shows, as last written.
    std::vector<u64> BarFrames;
};

}  // namespace plana::editor
