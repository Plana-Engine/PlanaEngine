#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "ContentBrowser.h"
#include "EditorSessionState.h"
#include "ViewMenu.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"

namespace plana::editor {

namespace {

[[nodiscard]] world::EntityId FindEntityOf(const world::World& World, const core::Json& Answer) {
    return World.FindEntityByUuid(core::Uuid::Parse(Answer.StringOr("uuid")).value_or(core::Uuid{}));
}

}  // namespace

core::Result<core::Json> EditorSession::ImplState::InvokeAsPerson(
    std::string_view CommandName,
    const core::Json& Params
) {
    core::Result<core::Json> Done = Commands->Invoke(CommandName, Params, agent::EditSource::Human());
    if (!Done) {
        StatusBanner = std::format("{}: {}", CommandName, Done.error().Message);
    }
    return Done;
}

void EditorSession::ImplState::RunAsPerson(std::string_view CommandName, const core::Json& Params) {
    if (const core::Result<core::Json> Done = Commands->Invoke(CommandName, Params, agent::EditSource::Human());
        !Done) {
        StatusBanner = std::format("{}: {}", CommandName, Done.error().Message);
    }
}

void EditorSession::ImplState::ShowFailure(const core::Result<void>& Done) {
    if (!Done) {
        StatusBanner = Done.error().Message;
    }
}

void EditorSession::ImplState::SetPaused(bool Paused) {
    RunAsPerson("sim_set_paused", {{"paused", Paused}});
}

void EditorSession::ImplState::StopPlay() {
    ViewportFocused = false;
    if (CurrentPlayState() == EditorPlayState::Editing) {
        return;
    }
    if (InvokeAsPerson("sim_stop")) {
        Selection.Clear();
        InitialSelectionDone = true;
        StatusBanner = "Stopped: the world is back as it was at Play, with your unsaved edits";
    }
}

void EditorSession::ImplState::ChangePlaySpeed(bool Faster) {
    const f64 Current = RuntimePtr->GetPlaySpeed();
    f64 Next = Current;
    if (Faster) {
        const auto Found = std::ranges::find_if(PlaySpeedSteps, [Current](f64 Step) {
            return Step > Current + 1.0e-6;
        });
        Next = (Found != PlaySpeedSteps.end()) ? *Found : PlaySpeedSteps.back();
    } else {
        const auto Found = std::ranges::find_if(PlaySpeedSteps.rbegin(), PlaySpeedSteps.rend(), [Current](f64 Step) {
            return Step < Current - 1.0e-6;
        });
        Next = (Found != PlaySpeedSteps.rend()) ? *Found : PlaySpeedSteps.front();
    }
    RunAsPerson("sim_set_speed", {{"speed", Next}});
}

void EditorSession::ImplState::PauseIfEditorStart() {
    if (Config.StartPaused) {
        // An effect shows nothing until it plays.
        SetPaused(RuntimePtr->FindOpenParticleEffect().empty());
    }
}

EditorPlayState EditorSession::ImplState::CurrentPlayState() const {
    // A rewind runs the simulation only to replay its ticks and pauses again: it never hands the game the input.
    if (!RuntimePtr->IsSimulationPaused() && !RuntimePtr->GetRewindTimeline().Seeking) {
        return EditorPlayState::Playing;
    }
    return RuntimePtr->HasPlayStarted() ? EditorPlayState::Paused : EditorPlayState::Editing;
}

void EditorSession::ImplState::StepOneTick() {
    if (!RuntimePtr->IsSimulationPaused()) {
        SetPaused(true);
        return;
    }
    // The running engine takes the tick on its next frame: no frame runs inside this call.
    RuntimePtr->RequestSimulationStep(1);
}

void EditorSession::ImplState::RewindTo(f64 TimeSec) {
    if (const runtime::RewindTimeline Rewind = RuntimePtr->GetRewindTimeline();
        Rewind.Seeking || Rewind.LengthSec <= 0.0) {
        return;
    }
    if (!RuntimePtr->IsSimulationPaused()) {
        SetPaused(true);
    }
    // The running engine replays the ticks over its next frames: no frame runs inside this call.
    if (const core::Result<core::Json> Started = RuntimePtr->RewindTo(std::max(TimeSec, 0.0)); !Started) {
        StatusBanner = std::format("rewind: {}", Started.error().Message);
    }
}

void EditorSession::ImplState::StepBackOneTick() {
    const runtime::RewindTimeline Rewind = RuntimePtr->GetRewindTimeline();
    if (CurrentPlayState() != EditorPlayState::Paused || Rewind.CurrentSec <= 0.0) {
        return;
    }
    RewindTo(Rewind.CurrentSec - RuntimePtr->GetConfig().GetFixedTimestepSec());
}

TimelineView EditorSession::ImplState::DescribeRewindTimeline() const {
    const runtime::RewindTimeline Rewind = RuntimePtr->GetRewindTimeline();
    const EditorPlayState Play = CurrentPlayState();
    // One width of the tracks shows this much of the play; a longer play scrolls sideways.
    constexpr f64 RewindWindowSec = 30.0;
    TimelineView View{
        .LengthSec = Rewind.LengthSec,
        .TimeSec = Rewind.CurrentSec,
        .WindowSec = RewindWindowSec,
        .Playing = Play == EditorPlayState::Playing,
        .Busy = Rewind.Seeking,
        .Note = Rewind.Seeking                 ? "editor.timeline.rewinding"
            : Rewind.LengthSec <= 0.0          ? "editor.timeline.empty"
            : Play == EditorPlayState::Playing ? "editor.timeline.recording"
                                               : "editor.timeline.paused",
    };
    if (Rewind.LengthSec <= 0.0) {
        return View;
    }
    // One track per input action, named with the keys bound to it, in the order each was first used, then the
    // changes made from outside.
    const runtime::RecordedPlay Recorded = RuntimePtr->DescribeRecordedPlay();
    const auto& Bindings = RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>();
    const core::StringId PlayerContext = RuntimePtr->GetInputContext();
    std::vector<core::StringId> TrackActions;
    for (const runtime::InputActionSpan& Span : Recorded.Inputs) {
        auto Found = std::ranges::find(TrackActions, Span.Action);
        if (Found == TrackActions.end()) {
            TrackActions.push_back(Span.Action);
            const std::string Keys = DescribeActionKeys(Bindings, PlayerContext, Span.Action);
            View.Tracks.push_back(
                TimelineTrack{
                    .Name = Keys.empty() ? std::string(Span.Action.GetText())
                                         : std::format("{} · {}", Span.Action.GetText(), Keys),
                }
            );
            Found = TrackActions.end() - 1;
        }
        View.Tracks[static_cast<usize>(Found - TrackActions.begin())].Items.push_back(
            TimelineItem{.StartSec = Span.StartSec, .EndSec = Span.EndSec}
        );
    }
    if (!Recorded.Changes.empty()) {
        TimelineTrack& Changes = View.Tracks.emplace_back(TimelineTrack{.Name = "changes"});
        for (const runtime::RecordedChange& Change : Recorded.Changes) {
            Changes.Items.push_back(
                TimelineItem{.StartSec = Change.TimeSec, .EndSec = Change.TimeSec, .Label = Change.Label}
            );
        }
    }
    return View;
}

void EditorSession::ImplState::ScrollTimeline(const platform::InputFrame& Input) {
    const std::optional<core::Vec2> Pointer = Shell.GetPointer();
    const std::optional<ui::UiNodeRect> Page = Shell.FindNode("page_timeline");
    if (Input.ScrollDelta == 0.0f || !Pointer.has_value() || !Page.has_value()) {
        return;
    }
    const core::Vec2 Inside = *Pointer - Page->MinPixels;
    if (Inside.x >= 0.0f && Inside.y >= 0.0f && Inside.x < Page->SizePixels.x && Inside.y < Page->SizePixels.y) {
        Timeline.ScrollBy(Input.ScrollDelta);
    }
}

void EditorSession::ImplState::RunTimelineRequest(const TimelineRequest& Request) {
    const runtime::RewindTimeline Rewind = RuntimePtr->GetRewindTimeline();
    const f64 TickSec = RuntimePtr->GetConfig().GetFixedTimestepSec();
    switch (Request.Action) {
        case TimelineRequest::Kind::Seek:
            RewindTo(Request.SeekSec);
            return;
        case TimelineRequest::Kind::ToStart:
            RewindTo(0.0);
            return;
        case TimelineRequest::Kind::StepBack:
            StepBackOneTick();
            return;
        case TimelineRequest::Kind::PlayPause:
            RunCommand(ShortcutCommand::TogglePause);
            return;
        case TimelineRequest::Kind::StepForward:
            // Inside the recorded play a step forward stays on it; at its end it plays one new tick.
            if (CurrentPlayState() == EditorPlayState::Paused &&
                Rewind.CurrentSec + (TickSec * 0.5) < Rewind.LengthSec) {
                RewindTo(Rewind.CurrentSec + TickSec);
            } else {
                StepOneTick();
            }
            return;
        case TimelineRequest::Kind::ToEnd:
            if (CurrentPlayState() == EditorPlayState::Paused) {
                RewindTo(Rewind.LengthSec);
            }
            return;
    }
}

void EditorSession::ImplState::RunCommand(ShortcutCommand Command) {
    switch (Command) {
        case ShortcutCommand::ShowHelp:
            ShowWindow(OpenWindow == EditorWindow::Help ? EditorWindow::None : EditorWindow::Help);
            return;
        case ShortcutCommand::OpenPreferences:
            ShowWindow(OpenWindow == EditorWindow::Preferences ? EditorWindow::None : EditorWindow::Preferences);
            return;
        case ShortcutCommand::OpenProjectSettings:
            ShowWindow(
                OpenWindow == EditorWindow::ProjectSettings ? EditorWindow::None : EditorWindow::ProjectSettings
            );
            return;
        case ShortcutCommand::ViewWireframe:
        case ShortcutCommand::ViewUnlit:
        case ShortcutCommand::ViewLit:
        case ShortcutCommand::ViewDetailLighting:
        case ShortcutCommand::ViewLightingOnly:
        case ShortcutCommand::ViewLightComplexity:
            RunVisualizationShortcut(*Commands, Command);
            return;
        case ShortcutCommand::SaveScene:
            if (RuntimePtr->GetLoadedScenePath().empty()) {
                OpenDialog(EditorDialog::SavePath);
            } else {
                SaveSceneAndModifiedTuning();
            }
            return;
        case ShortcutCommand::TogglePause:
            SetPaused(!RuntimePtr->IsSimulationPaused());
            return;
        case ShortcutCommand::StopPlay:
            StopPlay();
            return;
        case ShortcutCommand::ReloadAll:
            if (InvokeAsPerson("content_reload")) {
                StatusBanner = "Reloading every watched file";
            }
            return;
        case ShortcutCommand::StepOneTick:
            StepOneTick();
            return;
        case ShortcutCommand::CycleVisualization:
            CycleVisualizationMode(*Commands);
            return;
        case ShortcutCommand::ToggleDebugDraw:
            ToggleDebugDrawing(*Commands, HiddenDebugDraw);
            return;
        case ShortcutCommand::FocusSelection:
            FocusSelection();
            return;
        case ShortcutCommand::GizmoMove:
            Handles.Mode = GizmoMode::Move;
            return;
        case ShortcutCommand::GizmoRotate:
            Handles.Mode = GizmoMode::Rotate;
            return;
        case ShortcutCommand::GizmoScale:
            Handles.Mode = GizmoMode::Scale;
            return;
        case ShortcutCommand::CaptureViewport:
            // The capture draws a frame of its own, so it waits until this one is done.
            CaptureAsked = true;
            return;
        case ShortcutCommand::ToggleRecording:
            ToggleRecording();
            return;
        case ShortcutCommand::SearchCommands:
            OpenDialog(EditorDialog::SearchCommands);
            return;
        case ShortcutCommand::StepBackOneTick:
            StepBackOneTick();
            return;
        case ShortcutCommand::RenameSelected:
            if (RuntimePtr->GetWorld().IsAlive(Selection.GetActive())) {
                OpenDialog(EditorDialog::Rename);
            }
            return;
        case ShortcutCommand::DuplicateSelected:
            DuplicateSelected();
            return;
        case ShortcutCommand::DeleteSelected:
            DeleteSelected();
            return;
        case ShortcutCommand::Undo:
            TakeBackEdit("edit_undo", "Undo");
            return;
        case ShortcutCommand::Redo:
            TakeBackEdit("edit_redo", "Redo");
            return;
        case ShortcutCommand::PlaySlower:
            ChangePlaySpeed(false);
            return;
        case ShortcutCommand::PlayFaster:
            ChangePlaySpeed(true);
            return;
        case ShortcutCommand::NewAiChat:
            if (ChatPanel != nullptr) {
                SetImmersive(false);
                Shell.SelectPage("page_ai_chat");
                ViewportFocused = false;
                ChatPanel->StartNewChatAndFocus();
            }
            return;
        case ShortcutCommand::ReleaseViewportFocus:
            ViewportFocused = false;
            return;
        case ShortcutCommand::ToggleImmersive:
            SetImmersive(!Immersive);
            return;
    }
}

void EditorSession::ImplState::TakeBackEdit(std::string_view CommandName, std::string_view Label) {
    const core::Result<core::Json> Done = InvokeAsPerson(CommandName);
    if (!Done) {
        return;
    }
    StatusBanner = std::format("{}: {}", Label, Done->StringOr("summary"));
    for (const core::Json& Problem : (*Done)["problems"].Elements()) {
        StatusBanner += std::format("; {}", *Problem.AsString());
    }
}

std::vector<core::Json> EditorSession::ImplState::EditEachSelected(std::string_view CommandName) {
    std::vector<core::Uuid> Ids;
    const world::World& World = RuntimePtr->GetWorld();
    for (const world::EntityId Entity : Selection.ListTopmost(World)) {
        Ids.push_back(World.GetUuid(Entity));
    }
    // During a pointer drag these edits belong to the drag's step.
    agent::UndoStack& Undo = Commands->GetUndoStack();
    const bool OwnStep = !Undo.HasOpenGroup(agent::EditSource::Human());
    if (OwnStep) {
        Undo.BeginGroup(agent::EditSource::Human());
    }
    std::vector<core::Json> Done;
    for (const core::Uuid& Id : Ids) {
        if (core::Result<core::Json> Edited = InvokeAsPerson(CommandName, {{"uuid", Id.ToString()}})) {
            Done.push_back(std::move(*Edited));
        }
    }
    if (OwnStep) {
        Undo.EndGroup(agent::EditSource::Human());
    }
    return Done;
}

void EditorSession::ImplState::DuplicateSelected() {
    const std::vector<core::Json> Copies = EditEachSelected("entity_duplicate");
    if (Copies.empty()) {
        return;
    }
    Selection.Clear();
    for (const core::Json& Copy : Copies) {
        Selection.Add(FindEntityOf(RuntimePtr->GetWorld(), Copy));
    }
    StatusBanner = Copies.size() == 1u ? std::format("Duplicated '{}'", Copies.front().StringOr("name"))
                                       : std::format("Duplicated {} entities", Copies.size());
}

void EditorSession::ImplState::CreateEntity(std::string_view Name, core::Json Components) {
    const core::WorldPosition64 Point =
        FindViewportPoint(*RuntimePtr, 0.0f, 0.0f).value_or(core::WorldPosition64{0.0, 0.0, 0.0});
    Components["Transform"] = core::Json{{"position", {Point.X, Point.Y, Point.Z}}};
    const core::Json Params{{"name", Name}, {"components", std::move(Components)}};
    if (const core::Result<core::Json> Spawned = InvokeAsPerson("entity_spawn", Params)) {
        Selection.Set(FindEntityOf(RuntimePtr->GetWorld(), *Spawned));
        InitialSelectionDone = true;
        StatusBanner = std::format("Created '{}'", Name);
    }
}

void EditorSession::ImplState::DeleteSelected() {
    const std::vector<core::Json> Removed = EditEachSelected("entity_despawn");
    if (Removed.empty()) {
        return;
    }
    usize Count = 0;
    for (const core::Json& One : Removed) {
        Count += One["despawned_uuids"].Size();
    }
    Selection.ForgetDead(RuntimePtr->GetWorld());
    InitialSelectionDone = true;
    StatusBanner = std::format(
        "Deleted {} entities ({} takes it back)",
        Count,
        Preferences.Keys.DescribeFor(ShortcutCommand::Undo)
    );
}

void EditorSession::ImplState::FocusSelection() {
    // While playing, F belongs to the game (and the game camera draws the view).
    if (!RuntimePtr->GetViewerCameraInfo().Enabled) {
        return;
    }
    if (!RuntimePtr->GetWorld().IsAlive(Selection.GetActive())) {
        StatusBanner = "Focus: select an entity in the Outliner first";
        return;
    }
    std::optional<runtime::EntityBounds> Bounds;
    for (const world::EntityId& Entity : Selection.GetAll()) {
        const std::optional<runtime::EntityBounds> One =
            runtime::MeasureEntityBounds(RuntimePtr->GetWorld(), RuntimePtr->GetAssetManager(), {&Entity, 1});
        if (!One.has_value()) {
            continue;
        }
        Bounds = Bounds.has_value()
            ? runtime::EntityBounds{.Min = glm::min(Bounds->Min, One->Min), .Max = glm::max(Bounds->Max, One->Max)}
            : *One;
    }
    if (!Bounds.has_value()) {
        StatusBanner = "Focus: nothing selected has a position";
        return;
    }
    RuntimePtr->FocusViewerCamera(core::WorldPosition64(Bounds->GetCenter()), static_cast<f32>(Bounds->GetRadiusM()));
}

void EditorSession::ImplState::OpenSelectedPrefab() {
    const auto Instance = world::FindPrefabInstanceOf(RuntimePtr->GetWorld(), Selection.GetActive());
    if (ContentBrowser == nullptr || !Instance.has_value()) {
        return;
    }
    ContentBrowser->OpenFileWindow(Instance->Prefab.GetPath());
    StatusBanner = ContentBrowser->GetStatus();
}

void EditorSession::ImplState::SetImmersive(bool On) {
    if (On == Immersive) {
        return;
    }
    platform::Platform& Window = RuntimePtr->GetPlatform();
    if (On) {
        WindowFullScreenBeforeImmersive = Window.IsWindowFullScreen();
        Window.SetWindowFullScreen(true);
    } else {
        Window.SetWindowFullScreen(WindowFullScreenBeforeImmersive);
    }
    Immersive = On;
}

}  // namespace plana::editor
