#include "TimelinePanel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorShell.h"

namespace plana::editor {

const core::TypeDescriptor& EditorTimelineItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorTimelineItem>("One block of an Editor timeline track")
            .Field("Template", &EditorTimelineItem::Template)
            .Field("Left", &EditorTimelineItem::Left)
            .Field("Top", &EditorTimelineItem::Top)
            .Field("Width", &EditorTimelineItem::Width)
            .Field("Icon", &EditorTimelineItem::Icon)
            .Field("Label", &EditorTimelineItem::Label)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorTimelineResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorTimelineResource>("What the Timeline page shows")
            .Field("Fraction", &EditorTimelineResource::Fraction)
            .Field("Playhead", &EditorTimelineResource::Playhead)
            .Field("Text", &EditorTimelineResource::Text)
            .Field("Note", &EditorTimelineResource::Note)
            .Field("PlayIcon", &EditorTimelineResource::PlayIcon)
            .Field("Marks", &EditorTimelineResource::Marks)
            .Field("Tracks", &EditorTimelineResource::Tracks)
            .Field("Items", &EditorTimelineResource::Items)
            .Field("ScrollShown", &EditorTimelineResource::ScrollShown)
            .Field("Scroll", &EditorTimelineResource::Scroll)
            .Field("CameraShown", &EditorTimelineResource::CameraShown)
            .Field("CameraOn", &EditorTimelineResource::CameraOn)
            .Build();
    return Descriptor;
}

ShellPanel TimelinePanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.timeline_scrub"_id,
        "editor.timeline_scroll"_id,
        "editor.timeline_to_start"_id,
        "editor.timeline_step_back"_id,
        "editor.timeline_play"_id,
        "editor.timeline_step_forward"_id,
        "editor.timeline_to_end"_id,
        "editor.timeline_camera"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/timeline.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorTimelineResource>,
        .Actions = Actions,
    };
}

namespace {

constexpr std::string_view MomentItem = "engine://editor/ui/timeline_rows/moment.ui.json";
constexpr f64 WantedMarkCount = 8.0;
// A track row's height and gap in engine://editor/ui/timeline_rows/track.ui.json, and how far a block sits below the
// row's top edge.
constexpr f64 TrackPitchPixels = 23.0;
constexpr f64 BlockInsetPixels = 3.0;

// How far a block moves for one step of the mouse wheel, as a share of the shown window.
constexpr f64 WheelStepWindows = 0.1;

std::string Percent(f64 Fraction) {
    return std::format("{:.3f}%", std::clamp(Fraction, 0.0, 1.0) * 100.0);
}

// The smallest round step that puts at most about WantedMarkCount marks on the ruler.
f64 RulerStepSec(f64 WindowSec) {
    static constexpr std::array<f64, 13> Steps =
        {0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0};
    const auto Found = std::ranges::find_if(Steps, [WindowSec](f64 Step) {
        return WindowSec / Step <= WantedMarkCount;
    });
    return Found != Steps.end() ? *Found : Steps.back() * std::ceil(WindowSec / (Steps.back() * WantedMarkCount));
}

std::vector<EditorTimelineItem> ListMarks(f64 StartSec, f64 WindowSec) {
    std::vector<EditorTimelineItem> Marks;
    const f64 Step = RulerStepSec(WindowSec);
    const f64 FirstMark = std::ceil((StartSec / Step) - 1.0e-9);
    for (u32 Index = 0; (FirstMark + static_cast<f64>(Index)) * Step <= StartSec + WindowSec + 1.0e-9; ++Index) {
        const f64 TimeSec = (FirstMark + static_cast<f64>(Index)) * Step;
        Marks.push_back(
            EditorTimelineItem{
                .Left = Percent((TimeSec - StartSec) / WindowSec),
                .Label = Step < 1.0 ? std::format("{:.2f}", TimeSec) : std::format("{:.0f}", TimeSec),
            }
        );
    }
    return Marks;
}

// One row per track, and the blocks inside the shown window in one list, each moved down to its track's row.
void WriteTracks(const std::vector<TimelineTrack>& Tracks, f64 StartSec, f64 WindowSec, EditorTimelineResource& State) {
    State.Tracks.clear();
    State.Items.clear();
    const f64 EndSec = StartSec + WindowSec;
    for (usize Row = 0; Row < Tracks.size(); ++Row) {
        State.Tracks.push_back(EditorTimelineItem{.Icon = Tracks[Row].Icon, .Label = Tracks[Row].Name});
        const std::string Top = std::format("{:.0f}px", (static_cast<f64>(Row) * TrackPitchPixels) + BlockInsetPixels);
        for (const TimelineItem& Item : Tracks[Row].Items) {
            if (Item.EndSec < StartSec || Item.StartSec > EndSec) {
                continue;
            }
            const bool Moment = Item.EndSec <= Item.StartSec;
            const f64 ShownStart = std::max(Item.StartSec, StartSec);
            State.Items.push_back(
                EditorTimelineItem{
                    .Template = Moment ? std::string(MomentItem) : std::string(),
                    .Left = Percent((ShownStart - StartSec) / WindowSec),
                    .Top = Top,
                    .Width =
                        Moment ? std::string("0%") : Percent((std::min(Item.EndSec, EndSec) - ShownStart) / WindowSec),
                    .Label = Item.Label,
                }
            );
        }
    }
}

}  // namespace

f64 TimelinePanel::GetWindowSec() const {
    constexpr f64 SmallestWindowSec = 1.0;
    return Shown.WindowSec > 0.0 ? Shown.WindowSec : std::max(Shown.LengthSec, SmallestWindowSec);
}

f64 TimelinePanel::ClampStart(f64 StartSec) const {
    return std::clamp(StartSec, 0.0, std::max(0.0, Shown.LengthSec - GetWindowSec()));
}

void TimelinePanel::Update(const TimelineView& View, EditorTimelineResource& State) {
    const bool TimeMoved = View.TimeSec != Shown.TimeSec;
    const bool TracksChanged = View.LengthSec != Shown.LengthSec || View.Tracks != Shown.Tracks;
    if (TracksChanged) {
        Shown.Tracks = View.Tracks;
    }
    Shown.LengthSec = View.LengthSec;
    Shown.TimeSec = View.TimeSec;
    Shown.WindowSec = View.WindowSec;
    Busy = View.Busy;
    const f64 WindowSec = GetWindowSec();
    // While recording the window follows the newest moment; a seek or step out of the window brings it into view.
    if (View.Playing) {
        ViewStartSec = View.LengthSec - WindowSec;
    } else if (
        TimeMoved && !DraggedSec.has_value() && (View.TimeSec < ViewStartSec || View.TimeSec > ViewStartSec + WindowSec)
    ) {
        ViewStartSec = View.TimeSec - (WindowSec * 0.5);
    }
    ViewStartSec = ClampStart(ViewStartSec);

    const f64 ShownSec = DraggedSec.value_or(View.TimeSec);
    const f64 Place = (ShownSec - ViewStartSec) / WindowSec;
    State.Fraction = static_cast<f32>(std::clamp(Place, 0.0, 1.0));
    // A playhead outside the window is left of the clipped area.
    State.Playhead = Place >= 0.0 && Place <= 1.0 ? Percent(Place) : std::string("-100%");
    State.Text = std::format("{:.2f} / {:.2f} s", ShownSec, View.LengthSec);
    State.Note = View.Note;
    State.PlayIcon = View.Playing ? "editor.icon.pause" : "editor.icon.play";
    State.CameraShown = View.HasCamera;
    State.CameraOn = CameraFollowed;
    const f64 ScrollRangeSec = View.LengthSec - WindowSec;
    State.ScrollShown = ScrollRangeSec > 0.0;
    State.Scroll = ScrollRangeSec > 0.0 ? static_cast<f32>(ViewStartSec / ScrollRangeSec) : 0.0f;
    if (!TracksChanged && RowsStartSec == ViewStartSec) {
        return;
    }
    RowsStartSec = ViewStartSec;
    State.Marks = ListMarks(ViewStartSec, WindowSec);
    WriteTracks(View.LengthSec > 0.0 ? Shown.Tracks : std::vector<TimelineTrack>{}, ViewStartSec, WindowSec, State);
}

std::optional<TimelineRequest> TimelinePanel::RunAction(const ui::UiRequestedAction& Action) {
    using Kind = TimelineRequest::Kind;
    static constexpr std::array<std::pair<core::StringId, Kind>, 5> Buttons = {{
        {"editor.timeline_to_start"_id, Kind::ToStart},
        {"editor.timeline_step_back"_id, Kind::StepBack},
        {"editor.timeline_play"_id, Kind::PlayPause},
        {"editor.timeline_step_forward"_id, Kind::StepForward},
        {"editor.timeline_to_end"_id, Kind::ToEnd},
    }};
    if (Action.Action == "editor.timeline_scrub"_id) {
        if (Shown.LengthSec > 0.0) {
            const f64 Wanted = ViewStartSec + (static_cast<f64>(std::clamp(Action.Input, 0.0f, 1.0f)) * GetWindowSec());
            DraggedSec = std::min(Wanted, Shown.LengthSec);
            PendingSeekSec = DraggedSec;
        }
        return std::nullopt;
    }
    if (Action.Action == "editor.timeline_scroll"_id) {
        ViewStartSec = ClampStart(static_cast<f64>(Action.Input) * (Shown.LengthSec - GetWindowSec()));
        return std::nullopt;
    }
    if (Action.Action == "editor.timeline_camera"_id) {
        CameraFollowed = !CameraFollowed;
        return std::nullopt;
    }
    for (const auto& [Name, Button] : Buttons) {
        if (Action.Action == Name) {
            return TimelineRequest{.Action = Button};
        }
    }
    return std::nullopt;
}

std::optional<TimelineRequest> TimelinePanel::TakeSeek() {
    if (Busy || !PendingSeekSec.has_value()) {
        return std::nullopt;
    }
    // Busy until the next Update says otherwise: the source starts moving as soon as it takes the seek.
    Busy = true;
    const f64 SeekSec = *PendingSeekSec;
    PendingSeekSec.reset();
    return TimelineRequest{.Action = TimelineRequest::Kind::Seek, .SeekSec = SeekSec};
}

void TimelinePanel::EndDrag() {
    DraggedSec.reset();
}

void TimelinePanel::ScrollBy(f32 WheelSteps) {
    ViewStartSec = ClampStart(ViewStartSec - (static_cast<f64>(WheelSteps) * WheelStepWindows * GetWindowSec()));
}

}  // namespace plana::editor
