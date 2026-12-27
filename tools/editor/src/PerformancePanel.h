#pragma once

#include <array>
#include <string_view>
#include <vector>

#include "PanelRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/runtime/FrameHistory.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

// One bar of the Profiler frame graph: its height in the graph ("40%") and its panel style.
struct EditorBarItem {
    std::string Height = "0%";
    std::string Style = "editor_bar_fill";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorProfilerResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::vector<EditorBarItem> FrameBars;
    std::vector<EditorReportItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Performance page: recent frame times as a bar graph, the clicked (or slowest) frame broken down into stages and
// systems, the systems with the most total time and the GPU time per render pass. It reads the same records as the
// agent tool perf_inspect (runtime::FrameHistory, the system timings), so a person and an agent see the same numbers.
class PerformancePanel {
public:
    explicit PerformancePanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.frame_bar"_id,
        "editor.report_button"_id,
    };

    static constexpr f32 MinBarPitchPixels = 4.0f;
    static constexpr usize MaxBarCount = 120;

    // Rewrites the page's graph bars (at most what GraphWidthPixels fits, or MaxBarCount before layout) and rows.
    // The bars stay in place while one is Pressed.
    void Update(f32 GraphWidthPixels, bool Pressed);
    // A clicked bar picks its frame; the page's button shows the slowest frame again.
    void RunAction(const ui::UiRequestedAction& Action);

private:
    EditorContext& Editor;
    // FrameSample::FrameIndex of the frame picked in the graph; 0 shows the slowest recent frame.
    u64 PickedFrame = 0;
    // The frames when that one was picked; the graph stands still on them.
    runtime::FrameHistory PickedFrom;
    // The frame each bar of the graph shows, as last written.
    std::vector<u64> BarFrames;
};

}  // namespace plana::editor
