#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include "ContentBrowser.h"
#include "EditorSessionState.h"
#include "EntityRows.h"
#include "ThumbnailCache.h"
#include "ViewMenu.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/world/EntityLinks.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"

namespace plana::editor {

namespace {

[[nodiscard]] world::EntityId FindEntityOf(const world::World& World, const core::Json& Id) {
    return World.FindEntityByUuid(core::Uuid::Parse(*Id.AsString()).value_or(core::Uuid{}));
}

}  // namespace

void EditorSession::ImplState::ShowFailure(const core::Result<void>& Done) {
    if (!Done) {
        Editor.ShowError(Done.error().Message);
    }
}

void EditorSession::ImplState::SetPaused(bool Paused) {
    PersonPlays = !Paused;
    Editor.RunAsPerson("sim_set_paused", {{"paused", Paused}});
}

bool EditorSession::ImplState::CanStop() const {
    return CurrentPlayState() != EditorPlayState::Editing || Editor.RuntimePtr->GetSequencePreview().has_value();
}

void EditorSession::ImplState::StopPlay() {
    ViewportFocused = false;
    if (!CanStop()) {
        Editor.ShowStatus(Editor.Translate("editor.status.not_playing"));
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
    // A replay that an agent started holds the play; a person has no other button that ends it.
    if (Editor.RuntimePtr->IsReplayActive() && !Editor.RuntimePtr->GetRewindTimeline().Seeking) {
        Editor.RuntimePtr->StopReplay();
    }
    const core::Result<core::Json> Stopped = Editor.InvokeAsPerson("sim_stop");
    if (!Stopped) {
        return;
    }
    if (Effect.IsOpen()) {
        // At its start an effect shows nothing.
        ShowOnlyEmitters(ListShownEmitters());
        SetPaused(false);
        Editor.ShowStatus(Editor.Translate("editor.status.effect_restarted"));
        return;
    }
    Editor.ShowStatus(Editor.Translate(Editing ? "editor.status.preview_ended" : "editor.status.stopped"));
    if (const core::Json* const Skipped = Stopped->Find("skipped_edit_entities");
        Skipped != nullptr && !Skipped->IsEmpty()) {
        Editor.AddStatus("; " + Editor.Translate("editor.status.restore_skipped", {{"count", Skipped->Size()}}));
    }
}

void EditorSession::ImplState::RunActions(const std::vector<ui::UiRequestedAction>& Actions) {
    for (const ui::UiRequestedAction& Action : Actions) {
        ActionHandlers.at(Action.Action)(Action);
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
    if (Next == Current) {
        Editor.ShowStatus(Editor.Translate(Faster ? "editor.status.fastest" : "editor.status.slowest"));
        return;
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
    if (CurrentPlayState() == EditorPlayState::Paused && Rewind.NextTickSec.has_value()) {
        RewindTo(*Rewind.NextTickSec);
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
        Editor.ShowError(Editor.Translate("editor.status.rewind_failed", {{"reason", Started.error().Message}}));
    }
}

void EditorSession::ImplState::StepBackOneTick() {
    const runtime::RewindTimeline Rewind = Editor.RuntimePtr->GetRewindTimeline();
    if (Rewind.PastRecording) {
        Editor.ShowStatus(Editor.Translate("editor.timeline.full"));
        return;
    }
    if (CurrentPlayState() != EditorPlayState::Paused || Rewind.CurrentSec <= 0.0) {
        Editor.ShowStatus(Editor.Translate("editor.status.nothing_to_step_back"));
        return;
    }
    RewindTo(Rewind.PreviousTickSec);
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
            : Rewind.PastRecording             ? "editor.timeline.full"
            : Rewind.SinceSceneLoad            ? "editor.timeline.since_load"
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
    if (!Editor.Shell.IsPointerOn("page_timeline") || MenuOpen || Dialog.IsOpen() || IsPointerOnWindow()) {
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
    WindowOffset = {0.0f, 0.0f};
    PreferencesWindow.Reset();
    ProjectSettings.StopWaitingForKey();
    if (Window == EditorWindow::None) {
        return;
    }
    SetImmersive(false);
    ViewportFocused = false;
    if (Window == EditorWindow::Help) {
        if (const core::Result<void> Opened = HelpWindow.Open(); !Opened) {
            Editor.ShowError(Editor.Translate("editor.status.help_failed", {{"reason", Opened.error().Message}}));
            Editor.OpenWindow = EditorWindow::None;
        }
    }
}

bool EditorSession::ImplState::HasSelected() const {
    return Editor.RuntimePtr->GetWorld().IsAlive(Editor.Selection.GetActive());
}

bool EditorSession::ImplState::RequireSelected() {
    if (!HasSelected()) {
        Editor.ShowStatus(
            Editor.Translate(Effect.IsOpen() ? "editor.status.not_for_emitters" : "editor.status.select_first")
        );
        return false;
    }
    return true;
}

bool EditorSession::ImplState::ActsOnScene(ShortcutCommand Command) {
    using enum ShortcutCommand;
    constexpr std::array SceneOnly{SelectAll, PasteCopied, FocusSelection, GizmoMove, GizmoRotate, GizmoScale};
    return NeedsSelected(Command) || std::ranges::contains(SceneOnly, Command);
}

bool EditorSession::ImplState::NeedsSelected(ShortcutCommand Command) {
    using enum ShortcutCommand;
    constexpr std::array OfSelected{
        RenameSelected,
        DuplicateSelected,
        DeleteSelected,
        CopySelected,
        CutSelected,
        SnapToFloor,
        ToggleHidden,
    };
    return std::ranges::contains(OfSelected, Command);
}

bool EditorSession::ImplState::CanRunCommand(ShortcutCommand Command) const {
    if (Command == ShortcutCommand::Undo) {
        return Editor.Commands->GetUndoStack().TryGetNextUndo() != nullptr;
    }
    if (Command == ShortcutCommand::Redo) {
        return Editor.Commands->GetUndoStack().TryGetNextRedo() != nullptr;
    }
    if (Command == ShortcutCommand::SelectAll || Command == ShortcutCommand::PasteCopied) {
        return !Effect.IsOpen();
    }
    if (Effect.IsOpen() && NeedsSelected(Command)) {
        using enum ShortcutCommand;
        constexpr std::array OfEmitter{RenameSelected, DuplicateSelected, DeleteSelected};
        return !Effect.SelectedEmitter.empty() && std::ranges::contains(OfEmitter, Command);
    }
    return !NeedsSelected(Command) || HasSelected();
}

void EditorSession::ImplState::SelectNone() {
    Editor.Selection.Clear();
    Effect.SelectedEmitter.clear();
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
            if (Dialog.IsOpen()) {
                // It is the dialog that asks where to save, or whether to.
                if (Dialog.Kind == EditorDialog::SavePath || Dialog.Kind == EditorDialog::Unsaved) {
                    RunDialogAction({.Action = "editor.dialog_confirm"_id});
                }
                return;
            }
            FinishTyping();
            if (Editor.RuntimePtr->GetLoadedScenePath().empty() && !HasOnlySettingsToSave()) {
                OpenDialog(EditorDialog::SavePath);
            } else {
                SaveAll();
            }
            return;
        case ShortcutCommand::TogglePause:
            if (Editor.RuntimePtr->GetRewindTimeline().Seeking) {
                Editor.ShowStatus(Editor.Translate("editor.status.wait_for_rewind"));
                return;
            }
            if (Editor.RuntimePtr->IsSimulationPaused()) {
                FinishTyping();
                ViewportFocused = true;
                if (CurrentPlayState() == EditorPlayState::Editing && Editor.RuntimePtr->GetLoadedScenePath().empty()) {
                    Editor.ShowStatus(Editor.Translate("editor.status.plays_unsaved"));
                }
            }
            SetPaused(!Editor.RuntimePtr->IsSimulationPaused());
            return;
        case ShortcutCommand::StopPlay:
            StopPlay();
            return;
        case ShortcutCommand::ReloadAll:
            ContentBrowser->RetryThumbnails();
            if (Editor.InvokeAsPerson("content_reload")) {
                Editor.ShowStatus(Editor.Translate("editor.status.reloading"));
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
        case ShortcutCommand::ViewPerspective:
            Editor.RuntimePtr->ViewInPerspective();
            return;
        case ShortcutCommand::ViewTop:
            ViewAlongAxis(-core::Axis::Up);
            return;
        case ShortcutCommand::ViewFront:
            ViewAlongAxis(core::Axis::Forward);
            return;
        case ShortcutCommand::ViewSide:
            ViewAlongAxis(-core::Axis::Right);
            return;
        case ShortcutCommand::SnapToFloor:
            // End in the Outliner's list goes to its last row.
            if (!PressedOnOutliner && RequireSelected()) {
                SnapSelectedToFloor();
            }
            return;
        case ShortcutCommand::ToggleHidden:
            if (RequireSelected()) {
                Outliner.ToggleVisibility(Editor.Selection.GetActive());
            }
            return;
        case ShortcutCommand::GizmoMove:
            SetGizmoMode(GizmoMode::Move);
            return;
        case ShortcutCommand::GizmoRotate:
            SetGizmoMode(GizmoMode::Rotate);
            return;
        case ShortcutCommand::GizmoScale:
            SetGizmoMode(GizmoMode::Scale);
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
            OpenForSelected(EditorDialog::Rename);
            return;
        case ShortcutCommand::DuplicateSelected:
            DuplicateSelected();
            return;
        case ShortcutCommand::SelectAll:
            if (!Effect.IsOpen()) {
                Outliner.SelectAll();
            }
            return;
        case ShortcutCommand::CopySelected:
        case ShortcutCommand::CutSelected:
            if (CopySelected() && Command == ShortcutCommand::CutSelected) {
                DeleteSelected();
            }
            return;
        case ShortcutCommand::PasteCopied:
            PasteCopied();
            return;
        case ShortcutCommand::DeleteSelected:
            if (PressedOnKeys && OpenValue.GetRow().has_value() && OpenValue.CanRemoveKey()) {
                EditOpenValue(ui::UiRequestedAction{.Action = "editor.value_remove_key"_id});
            } else {
                DeleteSelected();
            }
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
    Editor.ShowStatus(std::format("{}: {}", Editor.Translate(Label), Editor.DescribeTakenBack(*Done)));
    if ((*Done)["by"] == "agent" && ChatPanel != nullptr) {
        ChatPanel->TellAgent(
            std::format("[Plana Editor] {}: the person ran it on your edit: {}", CommandName, Done->StringOr("summary"))
        );
    }
    if (const std::vector<core::Uuid> Revived = ReadUuids((*Done)["revived_uuids"]); !Revived.empty()) {
        const world::World& World = Editor.RuntimePtr->GetWorld();
        EntitySelection Back;
        for (const core::Uuid& Id : Revived) {
            Back.Add(World.FindEntityByUuid(Id));
        }
        Editor.Selection.SetRange(Back.ListTopmost(World));
    }
    for (const core::Json& Problem : (*Done)["problems"].Elements()) {
        Editor.AddStatus(std::format("; {}", *Problem.AsString()));
    }
}

EditorSession::ImplState::SelectedEdits EditorSession::ImplState::EditEachSelected(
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
    SelectedEdits Result;
    Editor.RunAsOneStep([&] {
        for (const core::Json& Params : Edits) {
            if (core::Result<core::Json> Edited = Editor.InvokeAsPerson(CommandName, Params)) {
                Result.Done.push_back(std::move(*Edited));
            } else if (++Result.Refused == 1u) {
                Result.FirstReason = Edited.error().Message;
            }
        }
    });
    return Result;
}

void EditorSession::ImplState::AddRefused(const SelectedEdits& Edits) {
    if (Edits.Refused > 0u) {
        Editor.AddStatus(
            "; " + Editor.Translate("editor.status.refused", {{"count", Edits.Refused}, {"reason", Edits.FirstReason}})
        );
    }
}

void EditorSession::ImplState::DuplicateSelected() {
    if (!Effect.SelectedEmitter.empty()) {
        AddEmitter(Effect.SelectedEmitter);
        return;
    }
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const std::vector<world::EntityId> Selected = Editor.Selection.ListTopmost(World);
    if (!RequireSelected()) {
        return;
    }
    core::Json Params{{"uuid", World.GetUuid(Selected.front()).ToString()}, {"with_uuids", core::Json::MakeArray()}};
    for (const world::EntityId Entity : Selected | std::views::drop(1)) {
        Params["with_uuids"].PushBack(World.GetUuid(Entity).ToString());
    }
    const bool FromGame = std::ranges::any_of(Selected, [&World](world::EntityId Entity) {
        return World.IsSpawnedAtRuntime(Entity);
    });
    SelectNewEntities("entity_duplicate", Params, "editor.status.duplicated", "editor.status.duplicated_several");
    if (FromGame) {
        Editor.AddStatus("; " + Editor.Translate("editor.status.duplicated_from_game"));
    }
}

void EditorSession::ImplState::SelectNewEntities(
    std::string_view CommandName,
    const core::Json& Params,
    std::string_view OneMade,
    std::string_view SeveralMade
) {
    const core::Result<core::Json> Made = Editor.InvokeAsPerson(CommandName, Params);
    if (!Made) {
        return;
    }
    const core::Json& Roots = (*Made)["root_uuids"];
    Editor.Selection.Clear();
    for (const core::Json& Root : Roots.Elements()) {
        Editor.Selection.Add(FindEntityOf(Editor.RuntimePtr->GetWorld(), Root));
    }
    Editor.ShowStatus(
        Roots.Size() == 1u ? Editor.Translate(OneMade, {{"name", Made->StringOr("name")}})
                           : Editor.Translate(SeveralMade, {{"count", Roots.Size()}})
    );
}

bool EditorSession::ImplState::CopySelected() {
    if (!RequireSelected()) {
        return false;
    }
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const std::vector<world::EntityId> Roots = Editor.Selection.ListTopmost(World);
    const core::Result<core::Json> Copied = world::CopyEntities(World, Roots);
    if (!Copied) {
        Editor.ShowError(Copied.error().Message);
        return false;
    }
    Editor.RuntimePtr->GetPlatform().SetClipboardText(core::ToCanonicalJsonText(*Copied));
    Editor.ShowStatus(
        Roots.size() == 1u ? Editor.Translate("editor.status.copied", {{"name", EntityLabel(World, Roots.front())}})
                           : Editor.Translate("editor.status.copied_several", {{"count", Roots.size()}})
    );
    return true;
}

void EditorSession::ImplState::PasteCopied() {
    const core::Result<core::Json> Copied = core::Json::Parse(Editor.RuntimePtr->GetPlatform().GetClipboardText());
    if (!Copied || (*Copied)["entities"].Elements().empty()) {
        Editor.ShowStatus(Editor.Translate("editor.status.nothing_to_paste"));
        return;
    }
    SelectNewEntities("entity_paste", {{"copied", *Copied}}, "editor.status.pasted", "editor.status.pasted_several");
}

bool EditorSession::ImplState::IsForPickedFile(ShortcutCommand Command) {
    const bool EditsPicked = Command == ShortcutCommand::RenameSelected ||
        Command == ShortcutCommand::DuplicateSelected || Command == ShortcutCommand::DeleteSelected ||
        Command == ShortcutCommand::CopySelected || Command == ShortcutCommand::CutSelected;
    if (!EditsPicked || ContentBrowser->GetPicked().empty()) {
        return false;
    }
    Editor.ShowStatus(
        Editor.Translate("editor.status.file_picked", {{"name", DescribeFileName(ContentBrowser->GetPicked())}})
    );
    return true;
}

namespace {

// The fields of living entities that still name one of Uuids.
usize CountLinksTo(const world::World& World, std::span<const std::string> Uuids) {
    usize Links = 0;
    for (const world::EntityId Entity : World.GetAliveEntitiesSorted()) {
        core::Json Saved = World.SerializeEntity(Entity, core::FieldFilter::All);
        world::ForEachEntityLink(
            World,
            Saved["components"],
            [&](std::string_view, std::string_view, const core::Json& Slot) {
                const std::string* const Text = Slot.AsString();
                Links += Text != nullptr && std::ranges::contains(Uuids, *Text) ? 1u : 0u;
            }
        );
    }
    return Links;
}

}  // namespace

void EditorSession::ImplState::DeleteSelected() {
    if (!Effect.SelectedEmitter.empty()) {
        DeleteEmitter();
        return;
    }
    if (!RequireSelected()) {
        return;
    }
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const std::string Name = EntityLabel(World, Editor.Selection.ListTopmost(World).front());
    std::vector<std::string> Doomed;
    for (const world::EntityId Entity : Editor.Selection.ListTopmost(World)) {
        for (const world::EntityId Each : World.CollectWithDescendants(Entity)) {
            Doomed.push_back(World.GetUuid(Each).ToString());
        }
    }
    const SelectedEdits Removed = EditEachSelected("entity_despawn", [](world::EntityId) {
        return core::Json::MakeObject();
    });
    if (Removed.Done.empty()) {
        return;
    }
    Editor.Selection.ForgetDead(World);
    const std::string Keys = Editor.DescribeKey(ShortcutCommand::Undo);
    const usize Count = Removed.Done.size();
    Editor.ShowStatus(
        Count == 1u && Removed.Refused == 0u
            ? Editor.Translate("editor.status.deleted", {{"name", Name}, {"keys", Keys}})
            : Editor.Translate("editor.status.deleted_several", {{"count", Count}, {"keys", Keys}})
    );
    if (const usize Links = CountLinksTo(World, Doomed); Links > 0u) {
        Editor.AddStatus("; " + Editor.Translate("editor.status.links_broken", {{"count", Links}}));
    }
    AddRefused(Removed);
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

// A drag goes on with the handle it took.
void EditorSession::ImplState::SetGizmoMode(GizmoMode Mode) {
    if (!Gizmo.GetDraggedHandle().has_value()) {
        Handles.Mode = Mode;
    }
}

void EditorSession::ImplState::FocusSelection() {
    if (!Editor.RuntimePtr->GetViewerCameraInfo().Enabled) {
        Editor.ShowStatus(Editor.Translate(
            "editor.status.focus_needs_viewer",
            {{"stop", Editor.DescribeKey(ShortcutCommand::StopPlay)}}
        ));
        return;
    }
    if (!RequireSelected()) {
        return;
    }
    const std::optional<runtime::EntityBounds> Bounds = MeasureSelectedBounds();
    if (!Bounds.has_value()) {
        Editor.ShowStatus(Editor.Translate("editor.status.focus_no_position"));
        return;
    }
    Editor.RuntimePtr->FocusViewerCamera(
        core::WorldPosition64(Bounds->GetCenter()),
        static_cast<f32>(Bounds->GetRadiusM())
    );
}

world::EntityId EditorSession::ImplState::FindUnpackable() const {
    const world::EntityId Active = Editor.Selection.GetActive();
    const bool Instance = Editor.RuntimePtr->GetWorld().Has<world::PrefabComponent>(Active) &&
        Active != Editor.RuntimePtr->FindOpenPrefabRoot();
    return Instance && !Editor.RuntimePtr->HasPlayStarted() ? Active : world::EntityId{};
}

void EditorSession::ImplState::UnpackSelected() {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    const world::EntityId Root = FindUnpackable();
    if (Editor.InvokeAsPerson("prefab_unpack", {{"uuid", World.GetUuid(Root).ToString()}})) {
        Editor.ShowStatus(Editor.Translate("editor.status.unpacked", {{"name", EntityLabel(World, Root)}}));
    }
}

void EditorSession::ImplState::OpenSelectedPrefab() {
    const auto Instance = world::FindPrefabInstanceOf(Editor.RuntimePtr->GetWorld(), Editor.Selection.GetActive());
    if (ContentBrowser == nullptr || !Instance.has_value()) {
        return;
    }
    ContentBrowser->OpenFileWindow(Instance->Prefab.GetPath());
    Editor.ShowStatus(ContentBrowser->GetStatus());
}

void EditorSession::ImplState::SetImmersive(bool On) {
    if (On == Immersive) {
        return;
    }
    platform::Platform& Window = Editor.RuntimePtr->GetPlatform();
    if (On) {
        WindowFullScreenBeforeImmersive = Window.IsWindowFullScreen();
        Window.SetWindowFullScreen(true);
        Editor.Shell.LeavePointer();
    } else {
        Window.SetWindowFullScreen(WindowFullScreenBeforeImmersive);
    }
    Immersive = On;
}

}  // namespace plana::editor
