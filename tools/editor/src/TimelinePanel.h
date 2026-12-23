#pragma once

#include <optional>
#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::editor {

struct EditorShellResource;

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
// request, so a drag's next seek waits.
struct TimelineView {
    f64 LengthSec = 0.0;
    f64 TimeSec = 0.0;
    f64 WindowSec = 0.0;
    bool Playing = false;
    bool Busy = false;
    std::string Note;
    std::vector<TimelineTrack> Tracks;
};

// What the person asked of a timeline: go to SeekSec, or one of the transport buttons.
struct TimelineRequest {
    enum class Kind : u8 { Seek, ToStart, StepBack, PlayPause, StepForward, ToEnd };
    Kind Action = Kind::Seek;
    f64 SeekSec = 0.0;
};

// The Timeline page of the bottom panel, after Unreal's Rewind Debugger: transport buttons, a ruler the person drags
// to move in time, a red playhead and one track per thing that happens over time. It draws a TimelineView and hands
// back what the person asked for as a TimelineRequest, without knowing what the time belongs to: the play a rewind
// goes back over is one source (EditorSessionCommands.cpp), and a cutscene sequence can be another that describes
// its tracks and takes the requests the same way.
class TimelinePanel {
public:
    // Writes the page's playhead, time, ruler, tracks and sideways scroll bar.
    void Update(const TimelineView& View, EditorShellResource& State);
    // The editor.timeline_* actions; nothing for any other action, or while the ruler is dragged (TakeSeek).
    [[nodiscard]] std::optional<TimelineRequest> RunAction(const ui::UiRequestedAction& Action);
    // While the ruler is dragged, a seek to where it is now, once the source is no longer Busy with the last one: the
    // scene follows the pointer as fast as the source can move.
    [[nodiscard]] std::optional<TimelineRequest> TakeSeek();
    // The pointer let go of the ruler: the playhead shows the source's time again.
    void EndDrag();
    // Mouse wheel over the page: moves the shown window sideways, a few seconds a step.
    void ScrollBy(f32 WheelSteps);

private:
    [[nodiscard]] f64 GetWindowSec() const;
    [[nodiscard]] f64 ClampStart(f64 StartSec) const;

    std::optional<f64> DraggedSec;
    std::optional<f64> PendingSeekSec;
    bool Busy = false;
    TimelineView Shown;
    f64 ViewStartSec = 0.0;
    std::optional<f64> RowsStartSec;
};

}  // namespace plana::editor
