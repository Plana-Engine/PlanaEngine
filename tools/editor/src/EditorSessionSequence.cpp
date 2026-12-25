// The Timeline page over a cutscene, while editing: its requests move a sequence preview, which the engine shows
// without starting the game.

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

#include "EditorSessionState.h"
#include "plana/core/EnumNames.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

// The Outliner's icons for the same kinds of entities.
std::string_view PickTrackIcon(runtime::SequenceTrackType Type) {
    switch (Type) {
        case runtime::SequenceTrackType::Camera:
            return "editor.icon.entity_camera";
        case runtime::SequenceTrackType::Animation:
            return "editor.icon.entity_character";
        case runtime::SequenceTrackType::Light:
            return "editor.icon.entity_light";
        case runtime::SequenceTrackType::Audio:
            return "editor.icon.entity_sound";
    }
    return "editor.icon.timeline";
}

}  // namespace

world::EntityId EditorSession::ImplState::FindTimelineSequence() const {
    if (CurrentPlayState() != EditorPlayState::Editing) {
        return {};
    }
    const world::World& World = Editor.RuntimePtr->GetWorld();
    if (const world::EntityId Active = Editor.Selection.GetActive();
        World.TryGet<world::SequencePlayerComponent>(Active) != nullptr) {
        return Active;
    }
    if (const std::optional<runtime::SequencePreview> Preview = Editor.RuntimePtr->GetSequencePreview()) {
        return World.FindEntityByUuid(Preview->Player);
    }
    return World.Find<world::SequencePlayerComponent>();
}

TimelineView EditorSession::ImplState::DescribeSequenceTimeline(world::EntityId Player) const {
    const std::optional<runtime::SequenceInfo> Sequence = Editor.RuntimePtr->DescribeSequence(Player);
    if (!Sequence.has_value()) {
        return TimelineView{.Note = "editor.timeline.sequence_missing"};
    }
    const std::optional<runtime::SequencePreview> Preview = Editor.RuntimePtr->GetSequencePreview();
    const bool Shown = Preview.has_value() && Preview->Player == Editor.RuntimePtr->GetWorld().GetUuid(Player);
    TimelineView View{
        .LengthSec = Sequence->LengthSec,
        .TimeSec = Shown ? std::min(Preview->TimeSec, Sequence->LengthSec) : 0.0,
        .Playing = Shown && Preview->Playing,
        .HasCamera = true,
        .Note = Shown ? "editor.timeline.sequence_shown" : "editor.timeline.sequence",
    };
    for (const runtime::SequenceTrackInfo& Track : Sequence->Tracks) {
        TimelineTrack& Out = View.Tracks.emplace_back(
            TimelineTrack{
                .Name =
                    Track.Name.IsEmpty() ? std::string(core::EnumName(Track.Type)) : std::string(Track.Name.GetText()),
                .Icon = std::string(PickTrackIcon(Track.Type)),
            }
        );
        for (const runtime::SequenceTrackSpan& Span : Track.Spans) {
            Out.Items.push_back(TimelineItem{.StartSec = Span.StartSec, .EndSec = Span.EndSec, .Label = Span.Label});
        }
    }
    return View;
}

void EditorSession::ImplState::RunSequenceRequest(world::EntityId Player, const TimelineRequest& Request) {
    const TimelineView Now = DescribeSequenceTimeline(Player);
    const f64 StepSec = Editor.RuntimePtr->GetConfig().GetFixedTimestepSec();
    const auto Show = [&](std::optional<f64> TimeSec, bool Playing) {
        if (TimeSec.has_value()) {
            TimeSec = std::clamp(*TimeSec, 0.0, Now.LengthSec);
        }
        // The running engine shows it on its next tick: no frame runs inside this call.
        ShowFailure(
            Editor.RuntimePtr->PreviewSequence(Editor.RuntimePtr->GetWorld().GetUuid(Player), TimeSec, Playing)
        );
    };
    switch (Request.Action) {
        case TimelineRequest::Kind::Seek:
            Show(Request.SeekSec, false);
            return;
        case TimelineRequest::Kind::ToStart:
            Show(0.0, Now.Playing);
            return;
        case TimelineRequest::Kind::StepBack:
            Show(Now.TimeSec - StepSec, false);
            return;
        case TimelineRequest::Kind::PlayPause:
            // At the end it plays from the start again.
            Show(Now.TimeSec >= Now.LengthSec ? std::optional(0.0) : std::nullopt, !Now.Playing);
            return;
        case TimelineRequest::Kind::StepForward:
            Show(Now.TimeSec + StepSec, false);
            return;
        case TimelineRequest::Kind::ToEnd:
            Show(Now.LengthSec, false);
            return;
    }
}

bool EditorSession::ImplState::IsSequenceCameraUsed() const {
    if (!Timeline.IsCameraFollowed()) {
        return false;
    }
    const std::optional<runtime::SequencePreview> Preview = Editor.RuntimePtr->GetSequencePreview();
    if (!Preview.has_value()) {
        return false;
    }
    const std::optional<runtime::SequenceInfo> Sequence =
        Editor.RuntimePtr->DescribeSequence(Editor.RuntimePtr->GetWorld().FindEntityByUuid(Preview->Player));
    return Sequence.has_value() &&
        std::ranges::contains(Sequence->Tracks, runtime::SequenceTrackType::Camera, &runtime::SequenceTrackInfo::Type);
}

}  // namespace plana::editor
