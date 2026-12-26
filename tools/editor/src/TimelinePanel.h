#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

// One row of the Timeline page: a track (Label its name), a mark of the ruler, or a block on the tracks. Left, Top and
// Width place a block over the tracks ("40%", "26px"); Template names its row file: empty for a stretch of time, or a
// moment.
struct EditorTimelineItem {
    std::string Template;
    std::string Left = "0%";
    std::string Top = "0px";
    std::string Width = "0%";
    std::string Icon = "editor.icon.timeline";
    std::string Label;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorTimelineResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // Timeline page: the playhead's place on the ruler (0 to 1, and as a length for the line over the tracks), the
    // time shown, the string key of the line beside it, the ruler's marks, the tracks and the blocks on them (one list,
    // each block placed on its track's row).
    f32 Fraction = 0.0f;
    std::string Playhead = "0%";
    std::string Text;
    std::string Note = "editor.timeline.empty";
    std::string PlayIcon = "editor.icon.play";
    std::vector<EditorTimelineItem> Marks;
    std::vector<EditorTimelineItem> Tracks;
    std::vector<EditorTimelineItem> Items;
    // The sideways scroll bar under the tracks, shown when the timeline is longer than one width: where the shown
    // window starts, 0 to 1.
    bool ScrollShown = false;
    f32 Scroll = 0.0f;
    // The button that looks through a cutscene's camera.
    bool CameraShown = false;
    bool CameraOn = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One block on a timeline track, in seconds from the timeline's start; EndSec == StartSec marks one moment.
struct TimelineItem {
    f64 StartSec = 0.0;
    f64 EndSec = 0.0;
    std::string Label;

    bool operator==(const TimelineItem&) const = default;
};

// Icon is a string key.
struct TimelineTrack {
    std::string Name;
    std::string Icon = "editor.icon.timeline";
    std::vector<TimelineItem> Items;

    bool operator==(const TimelineTrack&) const = default;
};

// What a timeline shows: how long it is, where its playhead is, and its tracks. Note is the string key of the line
// beside the time (what the timeline is, or why it is empty). WindowSec is how much time one width of the tracks
// shows (a longer timeline scrolls sideways), 0 for the whole length. Busy: the source is still moving to the last
// request, so a drag's next seek waits. HasCamera: the source moves a camera the view can look through.
struct TimelineView {
    f64 LengthSec = 0.0;
    f64 TimeSec = 0.0;
    f64 WindowSec = 0.0;
    bool Playing = false;
    bool Busy = false;
    bool HasCamera = false;
    std::string Note;
    std::vector<TimelineTrack> Tracks;
};

enum class TimelineActionKind : u8 { Seek, ToStart, StepBack, PlayPause, StepForward, ToEnd };

// What the person asked of a timeline: go to SeekSec, or one of the transport buttons.
struct TimelineAction {
    TimelineActionKind Kind = TimelineActionKind::Seek;
    f64 SeekSec = 0.0;
};

// The Timeline page of the bottom panel, after Unreal's Rewind Debugger: transport buttons, a ruler the person drags
// to move in time, a red playhead and one track per thing that happens over time. It draws a TimelineView and hands
// back what the person asked for as a TimelineAction, without knowing what the time belongs to: the play a rewind
// goes back over is one source (EditorSessionCommands.cpp), a cutscene sequence the other
// (EditorSessionSequence.cpp).
class TimelinePanel {
public:
    [[nodiscard]] static ShellPanel DescribePanel();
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

    // Writes the page's playhead, time, ruler, tracks and sideways scroll bar.
    void Update(const TimelineView& View, EditorTimelineResource& State);
    // Nothing while the ruler is dragged (TakeSeek) or for the scroll bar.
    [[nodiscard]] std::optional<TimelineAction> RunAction(const ui::UiRequestedAction& Action);
    // While the ruler is dragged, a seek to where it is now, once the source is no longer Busy with the last one: the
    // scene follows the pointer as fast as the source can move.
    [[nodiscard]] std::optional<TimelineAction> TakeSeek();
    // The pointer let go of the ruler: the playhead shows the source's time again.
    void EndDrag();
    // Mouse wheel over the page: moves the shown window sideways, a few seconds a step.
    void ScrollBy(f32 WheelSteps);
    // Off: look around freely while a cutscene is shown.
    [[nodiscard]] bool IsCameraFollowed() const noexcept {
        return CameraFollowed;
    }

private:
    [[nodiscard]] f64 GetWindowSec() const;
    [[nodiscard]] f64 ClampStart(f64 StartSec) const;

    bool CameraFollowed = true;
    std::optional<f64> DraggedSec;
    std::optional<f64> PendingSeekSec;
    bool Busy = false;
    TimelineView Shown;
    f64 ViewStartSec = 0.0;
    std::optional<f64> RowsStartSec;
};

}  // namespace plana::editor
