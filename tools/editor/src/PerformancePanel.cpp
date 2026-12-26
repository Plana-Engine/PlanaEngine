#include "PerformancePanel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorContext.h"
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
    return {
        .Screen = "engine://editor/ui/panels/profiler.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorProfilerResource>,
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

struct FramesSummary {
    f64 AverageMs = 0.0;
    u64 LongFrames = 0;
};

FramesSummary SummarizeFrames(const runtime::FrameHistory& Frames, f64 LongFrameMs) {
    FramesSummary Summary;
    for (usize Index = 0; Index < Frames.GetCount(); ++Index) {
        const f64 Ms = Frames.Get(Index).WallMs;
        Summary.AverageMs += Ms / static_cast<f64>(Frames.GetCount());
        Summary.LongFrames += Ms > LongFrameMs ? 1u : 0u;
    }
    return Summary;
}

void AddFrameBreakdown(
    const EditorContext& Editor,
    const runtime::FrameSample& Frame,
    bool Picked,
    std::vector<EditorReportItem>& Rows
) {
    Rows.push_back(Line(Editor.Translate(
        Picked ? "editor.profiler.picked_frame" : "editor.profiler.slowest_frame",
        {{"frame", Frame.FrameIndex}, {"ms", std::format("{:.2f}", Frame.WallMs)}, {"ticks", Frame.Ticks}}
    )));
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
    Rows.push_back(Line(Editor.Translate("editor.profiler.slowest_systems"), "editor_muted"));
    for (const runtime::FrameSystemTime& System : Frame.SlowestSystems) {
        if (System.System.IsEmpty()) {
            break;
        }
        Rows.push_back(Line(std::format("  {} : {:.3f} ms", System.System.GetText(), System.Ms)));
    }
}

}  // namespace

void PerformancePanel::Update(f32 GraphWidthPixels, bool Pressed) {
    const runtime::Runtime& Engine = *Editor.RuntimePtr;
    auto& State = Editor.Shell.GetResource<EditorProfilerResource>();
    if (Pressed && !BarFrames.empty()) {
        return;
    }
    const runtime::FrameHistory& Frames = PickedFrame != 0 ? PickedFrom : Engine.GetFrameHistory();
    const runtime::RuntimeStats& Stats = Engine.GetStats();
    const FramesSummary Recent = SummarizeFrames(Frames, Engine.GetLongFrameThresholdMs());
    std::vector<EditorReportItem>& Rows = State.Rows;
    Rows.clear();
    Rows.push_back(Line(Editor.Translate(
        "editor.profiler.frame",
        {{"ms", std::format("{:.2f}", Stats.LastFrameTimeMs)},
         {"fps", std::format("{:.0f}", Recent.AverageMs > 0.001 ? 1000.0 / Recent.AverageMs : 0.0)},
         {"average", std::format("{:.2f}", Recent.AverageMs)},
         {"p50", std::format("{:.2f}", Frames.GetWallMsPercentile(0.50))},
         {"p95", std::format("{:.2f}", Frames.GetWallMsPercentile(0.95))},
         {"p99", std::format("{:.2f}", Frames.GetWallMsPercentile(0.99))},
         {"long", Recent.LongFrames}}
    )));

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
            Rows.push_back(
                EditorReportItem{
                    .Template = std::string(ButtonRow),
                    .Label = Editor.Translate("editor.profiler.show_slowest")
                }
            );
        }
        AddFrameBreakdown(Editor, *Shown, Picked, Rows);
    }

    Rows.push_back(
        EditorReportItem{
            .Template = std::string(ColumnsRow),
            .Label = Editor.Translate("editor.profiler.system"),
            .Value = Editor.Translate("editor.profiler.total_ms"),
            .Third = Editor.Translate("editor.profiler.average_ms"),
            .Fourth = Editor.Translate("editor.profiler.longest_ms"),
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
            Editor.Translate("editor.profiler.gpu", {{"ms", std::format("{:.2f}", Device.GetLastGpuFrameTimeMs())}}),
            "editor_muted"
        ));
        for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
            Rows.push_back(Line(std::format("  {} : {:.3f} ms", Pass.Name, Pass.DurationMs)));
        }
    }
}

void PerformancePanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.frame_bar"_id && Action.Item.has_value() && *Action.Item < BarFrames.size()) {
        if (PickedFrame == 0) {
            PickedFrom = Editor.RuntimePtr->GetFrameHistory();
        }
        PickedFrame = BarFrames[*Action.Item];
    } else if (Action.Action == "editor.report_button"_id && Action.List == "performance_rows"_id) {
        PickedFrame = 0;
    }
}

}  // namespace plana::editor
