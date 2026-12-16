#include "PerformancePanel.h"

#include <imgui.h>

#include <algorithm>
#include <cinttypes>
#include <format>
#include <string_view>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/FrameHistory.h"
#include "plana/runtime/Runtime.h"

namespace plana::devtools {
namespace {

constexpr u32 ListedSystemCount = 10;
constexpr f32 GraphHeight = 90.0f;

const runtime::FrameSample* FindFrame(const runtime::FrameHistory& Frames, u64 FrameIndex) {
    for (usize Index = 0; Index < Frames.GetCount(); ++Index) {
        if (Frames.Get(Index).FrameIndex == FrameIndex) {
            return &Frames.Get(Index);
        }
    }
    return nullptr;
}

void DrawFrameBreakdown(const runtime::FrameSample& Frame, bool Picked) {
    ImGui::Text(
        "%s frame %" PRIu64 ": %.2f ms, %u tick(s)",
        Picked ? "Picked" : "Slowest recent",
        Frame.FrameIndex,
        Frame.WallMs,
        Frame.Ticks
    );
    if (ImGui::BeginTable("FrameStages", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
            const f64 Ms = Frame.StageMs[static_cast<usize>(Stage)];
            const std::string_view Name = core::EnumName(Stage);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(Name.data(), Name.data() + Name.size());
            ImGui::TableNextColumn();
            ImGui::ProgressBar(
                Frame.WallMs > 0.0 ? static_cast<f32>(Ms / Frame.WallMs) : 0.0f,
                ImVec2{-1.0f, 0.0f},
                std::format("{:.2f} ms", Ms).c_str()
            );
        }
        ImGui::EndTable();
    }
    ImGui::TextUnformatted("Slowest systems in this frame:");
    for (const runtime::FrameSystemTime& System : Frame.SlowestSystems) {
        if (System.System.IsEmpty()) {
            break;
        }
        const std::string_view Name = System.System.GetText();
        ImGui::BulletText("%.*s : %.3f ms", static_cast<i32>(Name.size()), Name.data(), System.Ms);
    }
}

}  // namespace

void PerformancePanel::Draw(const runtime::Runtime& Engine, bool* Open) {
    if (!*Open) {
        return;
    }
    if (!ImGui::Begin("Performance", Open)) {
        ImGui::End();
        return;
    }

    const runtime::FrameHistory& Frames = Engine.GetFrameHistory();
    const runtime::RuntimeStats& Stats = Engine.GetStats();
    const f64 Average = Stats.AverageFrameTimeMs;
    ImGui::Text(
        "Frame %.2f ms (%.0f FPS) | avg %.2f | p50 %.2f | p95 %.2f | p99 %.2f | long frames %" PRIu64,
        Stats.LastFrameTimeMs,
        Average > 0.001 ? 1000.0 / Average : 0.0,
        Average,
        Frames.GetWallMsPercentile(0.50),
        Frames.GetWallMsPercentile(0.95),
        Frames.GetWallMsPercentile(0.99),
        Stats.LongFrames
    );

    std::vector<f32> WallMs;
    WallMs.reserve(Frames.GetCount());
    for (usize Index = 0; Index < Frames.GetCount(); ++Index) {
        WallMs.push_back(static_cast<f32>(Frames.Get(Index).WallMs));
    }
    const f32 Peak = WallMs.empty() ? 0.0f : *std::ranges::max_element(WallMs);
    const f32 ScaleMax = std::max(Peak, static_cast<f32>(Engine.GetLongFrameThresholdMs()));
    ImGui::PlotHistogram(
        "##FrameTimes",
        WallMs.data(),
        static_cast<i32>(WallMs.size()),
        0,
        "recent frames (click one to break it down)",
        0.0f,
        ScaleMax,
        ImVec2{-1.0f, GraphHeight}
    );
    if (!WallMs.empty() && ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const f32 Left = ImGui::GetItemRectMin().x;
        const f32 Width = std::max(1.0f, ImGui::GetItemRectSize().x);
        const f32 Fraction = std::clamp((ImGui::GetMousePos().x - Left) / Width, 0.0f, 1.0f);
        const usize Index = std::min(static_cast<usize>(Fraction * static_cast<f32>(WallMs.size())), WallMs.size() - 1);
        PickedFrame = Frames.Get(Index).FrameIndex;
    }

    const runtime::FrameSample* Shown = (PickedFrame != 0) ? FindFrame(Frames, PickedFrame) : nullptr;
    const bool Picked = Shown != nullptr;
    if (!Picked) {
        PickedFrame = 0;
        Shown = Frames.FindSlowest();
    }
    if (Shown != nullptr) {
        DrawFrameBreakdown(*Shown, Picked);
        if (Picked && ImGui::SmallButton("Show slowest")) {
            PickedFrame = 0;
        }
    }

    if (ImGui::CollapsingHeader("Systems by total time", ImGuiTreeNodeFlags_DefaultOpen) &&
        ImGui::BeginTable("SystemTimes", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("System");
        ImGui::TableSetupColumn("Total ms");
        ImGui::TableSetupColumn("Avg ms");
        ImGui::TableSetupColumn("Max ms");
        ImGui::TableHeadersRow();
        for (const runtime::SystemTimingInfo& System : Engine.GetSystemsByTotalTime(ListedSystemCount)) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(System.Name.data(), System.Name.data() + System.Name.size());
            ImGui::TableNextColumn();
            ImGui::Text("%.1f", System.Timing.TotalMs);
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", System.Timing.TotalMs / static_cast<f64>(System.Timing.RunCount));
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", System.Timing.MaxMs);
        }
        ImGui::EndTable();
    }

    const render::Renderer* const Renderer = Engine.GetRenderer();
    if (Renderer != nullptr && ImGui::CollapsingHeader("GPU passes", ImGuiTreeNodeFlags_DefaultOpen)) {
        const rhi::Device& Device = Renderer->GetDevice();
        ImGui::Text("GPU frame %.2f ms (last measured frame)", Device.GetLastGpuFrameTimeMs());
        for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
            ImGui::BulletText("%-28s : %.3f ms", Pass.Name.c_str(), Pass.DurationMs);
        }
    }
    ImGui::End();
}

}  // namespace plana::devtools
