#include <algorithm>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include "ContentBrowser.h"
#include "EditorSessionState.h"
#include "ThumbnailCache.h"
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

void EditorSession::ImplState::ShowFailure(const core::Result<void>& Done) {
    if (!Done) {
        Editor.StatusBanner = Done.error().Message;
    }
}

void EditorSession::ImplState::SetPaused(bool Paused) {
    Editor.RunAsPerson("sim_set_paused", {{"paused", Paused}});
}

bool EditorSession::ImplState::CanStop() const {
    return CurrentPlayState() != EditorPlayState::Editing || Editor.RuntimePtr->GetSequencePreview().has_value();
}

void EditorSession::ImplState::StopPlay() {
    ViewportFocused = false;
    if (!CanStop()) {
        return;
    }
    if (Editor.RuntimePtr->HasPlayLeftItsScene()) {
        AskAboutUnsaved(agent::WorkLostBy::LeavingOpenScene, [this] {
            ReturnToEditing();
        });
    } else {
        ReturnToEditing();
    }
}

void EditorSession::ImplState::ReturnToEditing() {
    const bool Editing = CurrentPlayState() == EditorPlayState::Editing;
    const core::Result<core::Json> Stopped = Editor.InvokeAsPerson("sim_stop");
    if (!Stopped) {
        return;
    }
    Editor.StatusBanner = Editor.Translate(Editing ? "editor.status.preview_ended" : "editor.status.stopped");
    if (const core::Json* const Skipped = Stopped->Find("skipped_edit_entities");
        Skipped != nullptr && !Skipped->IsEmpty()) {
        Editor.StatusBanner += "; " + Editor.Translate("editor.status.restore_skipped", {{"count", Skipped->Size()}});
    }
}

void EditorSession::ImplState::RunActions(const std::vector<ui::UiRequestedAction>& Actions) {
    for (const ui::UiRequestedAction& Action : Actions) {
        if (!Editor.Shell.RunLayoutAction(Action) && !RunPanelAction(Action)) {
            RunShellAction(Action);
        }
    }
}

void EditorSession::ImplState::FinishTyping() {
    RunActions(Editor.Shell.FinishTyping());
}

void EditorSession::ImplState::ChangePlaySpeed(bool Faster) {
    const f64 Current = Editor.RuntimePtr->GetPlaySpeed();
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
    Editor.RunAsPerson("sim_set_speed", {{"speed", Next}});
}

void EditorSession::ImplState::PauseIfEditorStart() {
    if (Config.StartPaused) {
        // An effect shows nothing until it plays.
        SetPaused(Editor.RuntimePtr->FindOpenParticleEffect().empty());
    }
}

EditorPlayState EditorSession::ImplState::CurrentPlayState() const {
    // A rewind runs the simulation only to replay its ticks and pauses again: it never hands the game the input.
    if (!Editor.RuntimePtr->IsSimulationPaused() && !Editor.RuntimePtr->GetRewindTimeline().Seeking) {
        return EditorPlayState::Playing;
    }
    return Editor.RuntimePtr->HasPlayStarted() ? EditorPlayState::Paused : EditorPlayState::Editing;
}

void EditorSession::ImplState::StepOneTick() {
    const runtime::RewindTimeline Rewind = Editor.RuntimePtr->GetRewindTimeline();
    if (Rewind.Seeking) {
        return;
    }
    if (!Editor.RuntimePtr->IsSimulationPaused()) {
        SetPaused(true);
        return;
    }
    // Inside the recorded play a step forward stays on it; at its end it plays one new tick.
    if (const f64 TickSec = Editor.RuntimePtr->GetConfig().GetFixedTimestepSec();
        CurrentPlayState() == EditorPlayState::Paused && Rewind.CurrentSec + (TickSec * 0.5) < Rewind.LengthSec) {
        RewindTo(Rewind.CurrentSec + TickSec);
        return;
    }
    // The running engine takes the tick on its next frame: no frame runs inside this call.
    Editor.RuntimePtr->RequestSimulationStep(1);
}

void EditorSession::ImplState::RewindTo(f64 TimeSec) {
    if (const runtime::RewindTimeline Rewind = Editor.RuntimePtr->GetRewindTimeline();
        Rewind.Seeking || Rewind.LengthSec <= 0.0) {
        return;
    }
    if (!Editor.RuntimePtr->IsSimulationPaused()) {
        SetPaused(true);
    }
    // The running engine replays the ticks over its next frames: no frame runs inside this call.
    if (const core::Result<core::Json> Started = Editor.RuntimePtr->RewindTo(std::max(TimeSec, 0.0)); !Started) {
        Editor.StatusBanner = Editor.Translate("editor.status.rewind_failed", {{"reason", Started.error().Message}});
    }
}

void EditorSession::ImplState::StepBackOneTick() {
    const runtime::RewindTimeline Rewind = Editor.RuntimePtr->GetRewindTimeline();
    if (CurrentPlayState() != EditorPlayState::Paused || Rewind.CurrentSec <= 0.0) {
        return;
    }
    RewindTo(Rewind.CurrentSec - Editor.RuntimePtr->GetConfig().GetFixedTimestepSec());
}

TimelineView EditorSession::ImplState::DescribeRewindTimeline() const {
    const runtime::RewindTimeline Rewind = Editor.RuntimePtr->GetRewindTimeline();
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
    const runtime::RecordedPlay Recorded = Editor.RuntimePtr->DescribeRecordedPlay();
    const auto& Bindings = Editor.RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>();
    const core::StringId PlayerContext = Editor.RuntimePtr->GetInputContext();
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
        TimelineTrack& Changes = View.Tracks.emplace_back(
            TimelineTrack{.Name = Editor.Translate("editor.timeline.changes_track"), .Icon = "editor.icon.details"}
        );
        for (const runtime::RecordedChange& Change : Recorded.Changes) {
            Changes.Items.push_back(
                TimelineItem{.StartSec = Change.TimeSec, .EndSec = Change.TimeSec, .Label = Change.Label}
            );
        }
    }
    return View;
}

void EditorSession::ImplState::ScrollTimeline(const platform::InputFrame& Input) {
    const std::optional<core::Vec2> Pointer = Editor.Shell.GetPointer();
    const std::optional<ui::UiNodeRect> Page = Editor.Shell.FindNode("page_timeline");
    if (Input.ScrollDelta == 0.0f || !Pointer.has_value() || !Page.has_value()) {
        return;
    }
    const core::Vec2 Inside = *Pointer - Page->MinPixels;
    if (Inside.x >= 0.0f && Inside.y >= 0.0f && Inside.x < Page->SizePixels.x && Inside.y < Page->SizePixels.y) {
        Timeline.ScrollBy(Input.ScrollDelta);
    }
}

void EditorSession::ImplState::RunTimelineRequest(const TimelineRequest& Request) {
    if (const world::EntityId Sequence = FindTimelineSequence(); Sequence.IsValid()) {
        RunSequenceRequest(Sequence, Request);
        return;
    }
    const runtime::RewindTimeline Rewind = Editor.RuntimePtr->GetRewindTimeline();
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
            StepOneTick();
            return;
        case TimelineRequest::Kind::ToEnd:
            if (CurrentPlayState() == EditorPlayState::Paused) {
                RewindTo(Rewind.LengthSec);
            }
            return;
    }
}

void EditorSession::ImplState::ShowWindow(EditorWindow Window) {
    Editor.OpenWindow = Window;
    PreferencesWindow.Reset();
    ProjectSettings.StopWaitingForKey();
    if (Window == EditorWindow::None) {
        return;
    }
    SetImmersive(false);
    ViewportFocused = false;
    if (Window == EditorWindow::Help) {
        if (const core::Result<void> Opened = HelpWindow.Open(); !Opened) {
            Editor.StatusBanner = Editor.Translate("editor.status.help_failed", {{"reason", Opened.error().Message}});
            Editor.OpenWindow = EditorWindow::None;
        }
    }
}

void EditorSession::ImplState::RunCommand(ShortcutCommand Command) {
    switch (Command) {
        case ShortcutCommand::ShowHelp:
            ShowWindow(Editor.OpenWindow == EditorWindow::Help ? EditorWindow::None : EditorWindow::Help);
            return;
        case ShortcutCommand::OpenPreferences:
            ShowWindow(Editor.OpenWindow == EditorWindow::Preferences ? EditorWindow::None : EditorWindow::Preferences);
            return;
        case ShortcutCommand::OpenProjectSettings:
            ShowWindow(
                Editor.OpenWindow == EditorWindow::ProjectSettings ? EditorWindow::None : EditorWindow::ProjectSettings
            );
            return;
        case ShortcutCommand::ViewWireframe:
        case ShortcutCommand::ViewUnlit:
        case ShortcutCommand::ViewLit:
        case ShortcutCommand::ViewDetailLighting:
        case ShortcutCommand::ViewLightingOnly:
        case ShortcutCommand::ViewLightComplexity:
            RunVisualizationShortcut(*Editor.Commands, Command);
            return;
        case ShortcutCommand::SaveScene:
            FinishTyping();
            if (Editor.RuntimePtr->GetLoadedScenePath().empty()) {
                OpenDialog(EditorDialog::SavePath);
            } else {
                SaveAll();
            }
            return;
        case ShortcutCommand::TogglePause:
            if (Editor.RuntimePtr->GetRewindTimeline().Seeking) {
                Editor.StatusBanner = Editor.Translate("editor.status.wait_for_rewind");
                return;
            }
            SetPaused(!Editor.RuntimePtr->IsSimulationPaused());
            return;
        case ShortcutCommand::StopPlay:
            StopPlay();
            return;
        case ShortcutCommand::ReloadAll:
            if (Editor.InvokeAsPerson("content_reload")) {
                Editor.StatusBanner = Editor.Translate("editor.status.reloading");
            }
            return;
        case ShortcutCommand::StepOneTick:
            StepOneTick();
            return;
        case ShortcutCommand::CycleVisualization:
            CycleVisualizationMode(*Editor.Commands);
            return;
        case ShortcutCommand::ToggleDebugDraw:
            ToggleDebugDrawing(*Editor.Commands, HiddenDebugDraw);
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
            if (Editor.RuntimePtr->GetWorld().IsAlive(Editor.Selection.GetActive())) {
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
            TakeBackEdit("edit_undo", "editor.item.undo");
            return;
        case ShortcutCommand::Redo:
            TakeBackEdit("edit_redo", "editor.item.redo");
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
                Editor.Shell.SelectPage("page_ai_chat");
                ViewportFocused = false;
                AskForNewChat(std::nullopt);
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
    if (PointerDragging && !CancelPointerDrag()) {
        return;
    }
    const core::Result<core::Json> Done = Editor.InvokeAsPerson(CommandName);
    if (!Done) {
        return;
    }
    Editor.StatusBanner = std::format("{}: {}", Editor.Translate(Label), Done->StringOr("summary"));
    for (const core::Json& Problem : (*Done)["problems"].Elements()) {
        Editor.StatusBanner += std::format("; {}", *Problem.AsString());
    }
}

std::vector<core::Json> EditorSession::ImplState::EditEachSelected(
    std::string_view CommandName,
    const std::function<std::optional<core::Json>(world::EntityId)>& MakeParams
) {
    std::vector<core::Json> Edits;
    const world::World& World = Editor.RuntimePtr->GetWorld();
    for (const world::EntityId Entity : Editor.Selection.ListTopmost(World)) {
        if (std::optional<core::Json> Params = MakeParams(Entity)) {
            (*Params)["uuid"] = World.GetUuid(Entity).ToString();
            Edits.push_back(*std::move(Params));
        }
    }
    std::vector<core::Json> Done;
    Editor.RunAsOneStep([&] {
        for (const core::Json& Params : Edits) {
            if (core::Result<core::Json> Edited = Editor.InvokeAsPerson(CommandName, Params)) {
                Done.push_back(std::move(*Edited));
            }
        }
    });
    return Done;
}

void EditorSession::ImplState::DuplicateSelected() {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const std::vector<world::EntityId> Selected = Editor.Selection.ListTopmost(World);
    if (Selected.empty()) {
        return;
    }
    core::Json Params{{"uuid", World.GetUuid(Selected.front()).ToString()}, {"with_uuids", core::Json::MakeArray()}};
    for (const world::EntityId Entity : Selected | std::views::drop(1)) {
        Params["with_uuids"].PushBack(World.GetUuid(Entity).ToString());
    }
    const core::Result<core::Json> Copied = Editor.InvokeAsPerson("entity_duplicate", Params);
    if (!Copied) {
        return;
    }
    Editor.Selection.Clear();
    for (const core::Json& Root : (*Copied)["root_uuids"].Elements()) {
        Editor.Selection.Add(FindEntityOf(World, core::Json{{"uuid", Root}}));
    }
    Editor.StatusBanner = Selected.size() == 1u
        ? Editor.Translate("editor.status.duplicated", {{"name", Copied->StringOr("name")}})
        : Editor.Translate("editor.status.duplicated_several", {{"count", Selected.size()}});
}

void EditorSession::ImplState::CreateEntity(std::string_view Name, std::string_view Primitive, core::Json Components) {
    const core::WorldPosition64 Point =
        FindViewportPoint(*Editor.RuntimePtr, 0.0f, 0.0f).value_or(core::WorldPosition64{0.0, 0.0, 0.0});
    Components["Transform"] = core::Json{{"position", {Point.X, Point.Y, Point.Z}}};
    core::Json Params{{"name", Name}, {"components", std::move(Components)}};
    if (!Primitive.empty()) {
        Params["primitive"] = Primitive;
    }
    if (const core::Result<core::Json> Spawned = Editor.InvokeAsPerson("entity_spawn", Params)) {
        Editor.Selection.Set(FindEntityOf(Editor.RuntimePtr->GetWorld(), *Spawned));
        Outliner.SelectFirstEntity(false);
        Editor.StatusBanner = Editor.Translate("editor.status.created", {{"name", Name}});
    }
}

bool EditorSession::ImplState::IsForPickedFile(ShortcutCommand Command) {
    const bool EditsPicked = Command == ShortcutCommand::RenameSelected ||
        Command == ShortcutCommand::DuplicateSelected || Command == ShortcutCommand::DeleteSelected;
    if (!EditsPicked || ContentBrowser->GetPicked().empty()) {
        return false;
    }
    Editor.StatusBanner =
        Editor.Translate("editor.status.file_picked", {{"name", DescribeFileName(ContentBrowser->GetPicked())}});
    return true;
}

void EditorSession::ImplState::DeleteSelected() {
    const std::vector<core::Json> Removed = EditEachSelected("entity_despawn", [](world::EntityId) {
        return core::Json::MakeObject();
    });
    if (Removed.empty()) {
        return;
    }
    usize Count = 0;
    for (const core::Json& One : Removed) {
        Count += One["despawned_uuids"].Size();
    }
    Editor.Selection.ForgetDead(Editor.RuntimePtr->GetWorld());
    Outliner.SelectFirstEntity(false);
    Editor.StatusBanner = Editor.Translate(
        "editor.status.deleted",
        {{"count", Count}, {"keys", Editor.DescribeKey(ShortcutCommand::Undo)}}
    );
}

std::optional<runtime::EntityBounds> EditorSession::ImplState::MeasureSelectedBounds() const {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    std::optional<runtime::EntityBounds> Bounds;
    for (const world::EntityId Entity : Editor.Selection.ListTopmost(World)) {
        const std::optional<runtime::EntityBounds> Part = runtime::MeasureEntityBounds(
            World,
            Editor.RuntimePtr->GetAssetManager(),
            World.CollectWithDescendants(Entity)
        );
        if (Part.has_value()) {
            Bounds = Bounds.has_value() ? Bounds->JoinedWith(*Part) : *Part;
        }
    }
    return Bounds;
}

void EditorSession::ImplState::FocusSelection() {
    // While playing, F belongs to the game (and the game camera draws the view).
    if (!Editor.RuntimePtr->GetViewerCameraInfo().Enabled) {
        return;
    }
    if (!Editor.RuntimePtr->GetWorld().IsAlive(Editor.Selection.GetActive())) {
        Editor.StatusBanner = Editor.Translate("editor.status.select_first");
        return;
    }
    const std::optional<runtime::EntityBounds> Bounds = MeasureSelectedBounds();
    if (!Bounds.has_value()) {
        Editor.StatusBanner = Editor.Translate("editor.status.focus_no_position");
        return;
    }
    Editor.RuntimePtr->FocusViewerCamera(
        core::WorldPosition64(Bounds->GetCenter()),
        static_cast<f32>(Bounds->GetRadiusM())
    );
}

void EditorSession::ImplState::OpenSelectedPrefab() {
    const auto Instance = world::FindPrefabInstanceOf(Editor.RuntimePtr->GetWorld(), Editor.Selection.GetActive());
    if (ContentBrowser == nullptr || !Instance.has_value()) {
        return;
    }
    ContentBrowser->OpenFileWindow(Instance->Prefab.GetPath());
    Editor.StatusBanner = ContentBrowser->GetStatus();
}

void EditorSession::ImplState::SetImmersive(bool On) {
    if (On == Immersive) {
        return;
    }
    platform::Platform& Window = Editor.RuntimePtr->GetPlatform();
    if (On) {
        WindowFullScreenBeforeImmersive = Window.IsWindowFullScreen();
        Window.SetWindowFullScreen(true);
    } else {
        Window.SetWindowFullScreen(WindowFullScreenBeforeImmersive);
    }
    Immersive = On;
}

}  // namespace plana::editor
