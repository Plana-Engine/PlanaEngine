#include "PerformancePanel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorShell.h"
#include "plana/core/EnumNames.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/FrameHistory.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

const core::TypeDescriptor& EditorBarItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorBarItem>("One bar of the Editor's frame graph")
            .Field("Height", &EditorBarItem::Height)
            .Field("Style", &EditorBarItem::Style)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorProfilerResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorProfilerResource>("What the Profiler page shows")
            .Field("FrameBars", &EditorProfilerResource::FrameBars)
            .Field("Rows", &EditorProfilerResource::Rows)
            .Build();
    return Descriptor;
}

ShellPanel PerformancePanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.frame_bar"_id,
        "editor.report_button"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/profiler.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorProfilerResource>,
        .Actions = Actions,
    };
}

namespace {

constexpr u32 ListedSystemCount = 10;
constexpr std::string_view MeterRow = "engine://editor/ui/report_rows/meter.ui.json";
constexpr std::string_view ColumnsRow = "engine://editor/ui/report_rows/columns.ui.json";
constexpr std::string_view ButtonRow = "engine://editor/ui/report_rows/button.ui.json";

const runtime::FrameSample* FindFrame(const runtime::FrameHistory& Frames, u64 FrameIndex) {
    for (usize Index = 0; Index < Frames.GetCount(); ++Index) {
        if (Frames.Get(Index).FrameIndex == FrameIndex) {
            return &Frames.Get(Index);
        }
    }
    return nullptr;
}

std::string Percent(f64 Fraction) {
    return std::format("{:.1f}%", std::clamp(Fraction, 0.0, 1.0) * 100.0);
}

std::string BarHeightPercent(f64 Fraction) {
    return std::format("{}%", std::lround(std::clamp(Fraction, 0.0, 1.0) * 100.0));
}

usize MaxShownBars(f32 GraphWidthPixels) {
    if (!(GraphWidthPixels > 0.0f)) {
        return PerformancePanel::MaxBarCount;
    }
    const auto Fitted = static_cast<usize>(GraphWidthPixels / PerformancePanel::MinBarPitchPixels);
    return std::clamp<usize>(Fitted, 1u, PerformancePanel::MaxBarCount);
}

EditorReportItem Line(std::string Text, std::string Style = "editor_body") {
    return EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)};
}

void AddFrameBreakdown(const runtime::FrameSample& Frame, bool Picked, std::vector<EditorReportItem>& Rows) {
    Rows.push_back(Line(
        std::format(
            "{} frame {}: {:.2f} ms, {} tick(s)",
            Picked ? "Picked" : "Slowest recent",
            Frame.FrameIndex,
            Frame.WallMs,
            Frame.Ticks
        )
    ));
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        const f64 Ms = Frame.StageMs[static_cast<usize>(Stage)];
        Rows.push_back(
            EditorReportItem{
                .Template = std::string(MeterRow),
                .Label = std::string(core::EnumName(Stage)),
                .Value = std::format("{:.2f} ms", Ms),
                .Fill = Percent(Frame.WallMs > 0.0 ? Ms / Frame.WallMs : 0.0),
            }
        );
    }
    Rows.push_back(Line("Slowest systems in this frame:", "editor_muted"));
    for (const runtime::FrameSystemTime& System : Frame.SlowestSystems) {
        if (System.System.IsEmpty()) {
            break;
        }
        Rows.push_back(Line(std::format("  {} : {:.3f} ms", System.System.GetText(), System.Ms)));
    }
}

}  // namespace

void PerformancePanel::Update(const runtime::Runtime& Engine, f32 GraphWidthPixels, EditorProfilerResource& State) {
    const runtime::FrameHistory& Frames = Engine.GetFrameHistory();
    const runtime::RuntimeStats& Stats = Engine.GetStats();
    const f64 Average = Stats.AverageFrameTimeMs;
    std::vector<EditorReportItem>& Rows = State.Rows;
    Rows.clear();
    Rows.push_back(Line(
        std::format(
            "Frame {:.2f} ms ({:.0f} FPS) | avg {:.2f} | p50 {:.2f} | p95 {:.2f} | p99 {:.2f} | long frames {}",
            Stats.LastFrameTimeMs,
            Average > 0.001 ? 1000.0 / Average : 0.0,
            Average,
            Frames.GetWallMsPercentile(0.50),
            Frames.GetWallMsPercentile(0.95),
            Frames.GetWallMsPercentile(0.99),
            Stats.LongFrames
        )
    ));

    const usize TotalFrames = Frames.GetCount();
    const usize ShownBars = std::min(TotalFrames, MaxShownBars(GraphWidthPixels));
    const usize FirstBarFrame = TotalFrames - ShownBars;
    f64 Peak = Engine.GetLongFrameThresholdMs();
    for (usize Index = FirstBarFrame; Index < TotalFrames; ++Index) {
        Peak = std::max(Peak, Frames.Get(Index).WallMs);
    }
    State.FrameBars.clear();
    State.FrameBars.reserve(ShownBars);
    BarFrames.clear();
    BarFrames.reserve(ShownBars);
    for (usize Index = FirstBarFrame; Index < TotalFrames; ++Index) {
        const runtime::FrameSample& Frame = Frames.Get(Index);
        State.FrameBars.push_back(
            EditorBarItem{
                .Height = BarHeightPercent(Peak > 0.0 ? Frame.WallMs / Peak : 0.0),
                .Style = Frame.FrameIndex == PickedFrame              ? "editor_bar_picked"
                    : Frame.WallMs > Engine.GetLongFrameThresholdMs() ? "editor_bar_long"
                                                                      : "editor_bar_fill",
            }
        );
        BarFrames.push_back(Frame.FrameIndex);
    }

    const runtime::FrameSample* Shown = (PickedFrame != 0) ? FindFrame(Frames, PickedFrame) : nullptr;
    const bool Picked = Shown != nullptr;
    if (!Picked) {
        PickedFrame = 0;
        Shown = Frames.FindSlowest();
    }
    if (Shown != nullptr) {
        if (Picked) {
            Rows.push_back(EditorReportItem{.Template = std::string(ButtonRow), .Label = "Show slowest"});
        }
        AddFrameBreakdown(*Shown, Picked, Rows);
    }

    Rows.push_back(
        EditorReportItem{
            .Template = std::string(ColumnsRow),
            .Label = "System",
            .Value = "Total ms",
            .Third = "Avg ms",
            .Fourth = "Max ms",
            .Style = "editor_muted",
        }
    );
    for (const runtime::SystemTimingInfo& System : Engine.GetSystemsByTotalTime(ListedSystemCount)) {
        Rows.push_back(
            EditorReportItem{
                .Template = std::string(ColumnsRow),
                .Label = std::string(System.Name),
                .Value = std::format("{:.1f}", System.Timing.TotalMs),
                .Third = std::format("{:.3f}", System.Timing.TotalMs / static_cast<f64>(System.Timing.RunCount)),
                .Fourth = std::format("{:.3f}", System.Timing.MaxMs),
            }
        );
    }

    if (const render::Renderer* const Renderer = Engine.TryGetRenderer(); Renderer != nullptr) {
        const rhi::Device& Device = Renderer->GetDevice();
        Rows.push_back(Line(
            std::format("GPU frame {:.2f} ms (last measured frame)", Device.GetLastGpuFrameTimeMs()),
            "editor_muted"
        ));
        for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
            Rows.push_back(Line(std::format("  {} : {:.3f} ms", Pass.Name, Pass.DurationMs)));
        }
    }
}

void PerformancePanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.frame_bar"_id && Action.Item.has_value() && *Action.Item < BarFrames.size()) {
        PickedFrame = BarFrames[*Action.Item];
    } else if (Action.Action == "editor.report_button"_id && Action.List == "performance_rows"_id) {
        PickedFrame = 0;
    }
}

}  // namespace plana::editor
