#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "GitCheckout.h"
#include "ViewMenu.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputActionMap.h"

namespace plana::editor {

ShellMenuRow EditorSession::ImplState::CommandRow(const char* Label, ShortcutCommand Command, bool GroupStart) {
    return ShellMenuRow{
        .Item =
            EditorMenuItem{
                .Label = Label,
                .Keys = Editor.Preferences.Keys.LabelFor(Command),
                .Disabled = !CanRunCommand(Command),
                .GroupStart = GroupStart,
            },
        .Run = [this, Command] {
            RunCommand(Command);
        },
    };
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListFileRows() {
    std::vector<ShellMenuRow> Rows{
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.load_scene"},
            .Run =
                [this] {
                    OpenDialog(EditorDialog::LoadScene);
                },
        },
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.new_scene"},
            .Run =
                [this] {
                    AskAboutUnsaved(agent::WorkLostBy::OpeningAnotherScene, [this] {
                        if (!Editor.InvokeAsPerson("scene_clear", {{"scene_name", "empty"}})) {
                            return;
                        }
                        PauseIfEditorStart();
                        Editor.ShowStatus(Editor.Translate("editor.status.new_scene"));
                        Editor.Selection.Clear();
                        Outliner.ShowNewScene();
                    });
                },
        },
        CommandRow("editor.item.save_scene", ShortcutCommand::SaveScene, true),
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.save_scene_as"},
            .Run =
                [this] {
                    OpenDialog(EditorDialog::SavePath);
                },
        },
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.import", .GroupStart = true},
            .Run =
                [this] {
                    PickFilesToImport();
                },
        },
        CommandRow("editor.item.reload_all", ShortcutCommand::ReloadAll, true),
    };
    bool First = true;
    for (const std::string& Scene : ListRecentScenes()) {
        Rows.push_back(
            ShellMenuRow{
                .Item =
                    EditorMenuItem{
                        .Label = "editor.item.recent_scene",
                        .Text = DescribeFileName(Scene),
                        .GroupStart = std::exchange(First, false),
                    },
                .Run = [this, Scene] {
                    PickScene(Scene);
                },
            }
        );
    }
    Rows.push_back(
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.exit", .GroupStart = true},
            .Run = [this] {
                AskToQuit();
            },
        }
    );
    return Rows;
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListPlayOptionsRows() {
    return {
        // The buttons beside it play, stop and step; this drop-down holds the play speed.
        CommandRow("editor.item.slower", ShortcutCommand::PlaySlower),
        CommandRow("editor.item.faster", ShortcutCommand::PlayFaster),
        ShellMenuRow{
            .Item =
                EditorMenuItem{
                    .Label = "editor.item.normal_speed",
                    .Checked = Editor.RuntimePtr->GetPlaySpeed() == 1.0
                },
            .Run = [this] {
                Editor.RunAsPerson("sim_set_speed", {{"speed", 1.0}});
            },
        },
    };
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListEditRows() {
    return {
        CommandRow("editor.item.undo", ShortcutCommand::Undo),
        CommandRow("editor.item.redo", ShortcutCommand::Redo),
        CommandRow("editor.item.rename", ShortcutCommand::RenameSelected, true),
        CommandRow("editor.item.cut", ShortcutCommand::CutSelected),
        CommandRow("editor.item.copy", ShortcutCommand::CopySelected),
        CommandRow("editor.item.paste", ShortcutCommand::PasteCopied),
        CommandRow("editor.item.duplicate", ShortcutCommand::DuplicateSelected),
        CommandRow("editor.item.delete", ShortcutCommand::DeleteSelected),
        CommandRow("editor.item.select_all", ShortcutCommand::SelectAll, true),
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.deselect", .Disabled = !HasSelected()},
            .Run =
                [this] {
                    Editor.Selection.Clear();
                },
        },
        ShellMenuRow{
            .Item =
                EditorMenuItem{
                    .Label = "editor.item.add_component",
                    .Disabled = !HasSelected() && !Effect.IsOpen(),
                    .GroupStart = true,
                },
            .Run =
                [this] {
                    OpenForSelected(EditorDialog::AddComponent);
                },
        },
        ShellMenuRow{
            .Item =
                EditorMenuItem{
                    .Label = "editor.item.make_prefab",
                    .Disabled = !HasSelected() || Editor.RuntimePtr->FindOpenPrefabRoot().IsValid(),
                },
            .Run =
                [this] {
                    OpenForSelected(EditorDialog::MakePrefab);
                },
        },
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.make_prefab_variant"},
            .Run =
                [this] {
                    OpenVariantDialog();
                },
        },
        CommandRow("editor.item.preferences", ShortcutCommand::OpenPreferences, true),
        CommandRow("editor.panel.project_settings", ShortcutCommand::OpenProjectSettings),
    };
}

std::vector<DialogChoice> EditorSession::ImplState::ListAgentChoices() {
    std::vector<DialogChoice> Choices;
    for (const AiChatAgentChoice& Agent : ChatPanel->ListAgents()) {
        const usize Index = Choices.size();
        const bool Selected = Agent.Selected;
        Choices.push_back({
            .Label = Agent.Name,
            .Detail = Selected    ? Editor.Translate("editor.chat.agent_selected")
                : Agent.Installed ? std::string()
                                  : Editor.Translate("editor.chat.agent_missing"),
            .Run = [this, Index, Selected] {
                if (!Selected) {
                    AskForNewChat(Index);
                }
            },
        });
    }
    return Choices;
}

std::vector<DialogChoice> EditorSession::ImplState::ListChatModeChoices() {
    const agent::AiChatSession& Session = ChatPanel->GetSession();
    std::vector<DialogChoice> Choices;
    for (const agent::AiChatMode& Mode : Session.GetModes()) {
        Choices.push_back({
            .Label = Mode.Name,
            .Detail =
                Mode.Id == Session.GetCurrentModeId() ? Editor.Translate("editor.chat.agent_selected") : std::string(),
            .Run = [this, Id = Mode.Id] {
                ChatPanel->PickMode(Id);
            },
        });
    }
    return Choices;
}

void EditorSession::ImplState::AskForNewChat(std::optional<usize> Agent) {
    NewChatAgent = Agent;
    if (ChatPanel->HasConversation()) {
        OpenDialog(EditorDialog::NewChat);
    } else {
        ChatPanel->StartNewChat(Agent);
    }
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListViewRows() {
    return {
        CommandRow("editor.item.immersive", ShortcutCommand::ToggleImmersive, true),
        CommandRow("editor.item.view_perspective", ShortcutCommand::ViewPerspective, true),
        CommandRow("editor.item.view_top", ShortcutCommand::ViewTop),
        CommandRow("editor.item.view_front", ShortcutCommand::ViewFront),
        CommandRow("editor.item.view_side", ShortcutCommand::ViewSide),
        ShellMenuRow{
            .Item =
                EditorMenuItem{
                    .Label = "editor.item.view_from_selected",
                    .Disabled = !HasSelected() || !IsViewerCameraUsed(),
                    .GroupStart = true,
                },
            .Run =
                [this] {
                    ViewFromSelected();
                },
        },
        ShellMenuRow{
            .Item =
                EditorMenuItem{
                    .Label = "editor.item.move_to_view",
                    .Disabled = !HasSelected() || !IsViewerCameraUsed(),
                },
            .Run =
                [this] {
                    MoveSelectedToView();
                },
        },
        CommandRow("editor.item.capture_viewport", ShortcutCommand::CaptureViewport, true),
        CommandRow(
            IsRecording() ? "editor.item.stop_recording" : "editor.item.record_viewport",
            ShortcutCommand::ToggleRecording
        ),
    };
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListWindowRows() {
    std::vector<ShellMenuRow> Rows;
    Rows.reserve(ShellPages.size() + 1u);
    for (const ShellPage& Page : ShellPages) {
        Rows.push_back(
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = Page.Label},
                .Run = [this, Page] {
                    Editor.Shell.SelectPage(Page.Page);
                },
            }
        );
    }
    Rows.push_back(CommandRow("editor.item.new_ai_chat", ShortcutCommand::NewAiChat, true));
    return Rows;
}

std::vector<DialogChoice> EditorSession::ImplState::ListCommandChoices() {
    static constexpr std::array<std::pair<ShellMenu, std::string_view>, static_cast<usize>(ShellMenu::Count)> Names = {{
        {ShellMenu::File, "editor.menu.file"},
        {ShellMenu::Edit, "editor.menu.edit"},
        {ShellMenu::Create, "editor.menu.create"},
        {ShellMenu::View, "editor.menu.view"},
        {ShellMenu::Visualization, "editor.menu.visualization"},
        {ShellMenu::Show, "editor.menu.show"},
        {ShellMenu::Window, "editor.menu.window"},
        {ShellMenu::Help, "editor.menu.help"},
        {ShellMenu::PlayOptions, "editor.menu.play"},
        {ShellMenu::Snap, "editor.menu.snap"},
    }};
    UpdateMenus(Editor.Shell.GetResource());
    std::vector<DialogChoice> Choices;
    for (const auto& [Menu, Name] : Names) {
        for (const ShellMenuRow& Row : ShellMenus[static_cast<usize>(Menu)]) {
            if (Row.Item.Disabled || !Row.Run) {
                continue;
            }
            Choices.push_back(
                DialogChoice{
                    .Label = std::format("{}: {}", Editor.Translate(Name), Editor.Shell.DescribeMenuItem(Row.Item)),
                    .Detail = Row.Item.Keys,
                    .Run = Row.Run,
                }
            );
        }
    }
    // What only a toolbar button or a key does; a menu row shows its command's key.
    for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
        const EditorShortcut& Shortcut = EditorShortcuts[Row];
        const std::string Keys = KeyChordLabel(Editor.Preferences.Keys.GetChord(Row));
        if (Keys.empty() || Shortcut.InDialog || !CanRunCommand(Shortcut.Command) ||
            std::ranges::contains(Choices, Keys, &DialogChoice::Detail)) {
            continue;
        }
        Choices.push_back(
            DialogChoice{
                .Label = Editor.Translate(Shortcut.Action),
                .Detail = Keys,
                .Run = [this, Command = Shortcut.Command] {
                    RunCommand(Command);
                },
            }
        );
    }
    return Choices;
}

void EditorSession::ImplState::UpdateMenus(EditorShellResource& State) {
    ShellMenus[static_cast<usize>(ShellMenu::File)] = ListFileRows();
    ShellMenus[static_cast<usize>(ShellMenu::Edit)] = ListEditRows();
    ShellMenus[static_cast<usize>(ShellMenu::Create)] = ListCreateRows();
    ShellMenus[static_cast<usize>(ShellMenu::View)] = ListViewRows();
    ShellMenus[static_cast<usize>(ShellMenu::Visualization)] =
        ListVisualizationRows(*Editor.Commands, Editor.Preferences.Keys);
    ShellMenus[static_cast<usize>(ShellMenu::Show)] = ListShowRows(*Editor.Commands);
    ShellMenus[static_cast<usize>(ShellMenu::Window)] = ListWindowRows();
    ShellMenus[static_cast<usize>(ShellMenu::Help)] = {
        CommandRow("editor.item.engine_help", ShortcutCommand::ShowHelp),
        CommandRow("editor.item.search_commands", ShortcutCommand::SearchCommands),
    };
    ShellMenus[static_cast<usize>(ShellMenu::PlayOptions)] = ListPlayOptionsRows();
    ShellMenus[static_cast<usize>(ShellMenu::Snap)] = ListSnapRows();

    const auto Items = [this](ShellMenu Menu) {
        std::vector<EditorMenuItem> Out;
        for (const ShellMenuRow& Row : ShellMenus[static_cast<usize>(Menu)]) {
            Out.push_back(Row.Item);
        }
        return Out;
    };
    State.FileMenu = Items(ShellMenu::File);
    State.EditMenu = Items(ShellMenu::Edit);
    State.CreateMenu = Items(ShellMenu::Create);
    State.ViewMenu = Items(ShellMenu::View);
    State.VisualizationMenu = Items(ShellMenu::Visualization);
    State.ShowMenu = Items(ShellMenu::Show);
    State.WindowMenu = Items(ShellMenu::Window);
    State.HelpMenu = Items(ShellMenu::Help);
    State.PlayOptionsMenu = Items(ShellMenu::PlayOptions);
    State.SnapMenu = Items(ShellMenu::Snap);
}

void EditorSession::ImplState::UpdateGitStatus(EditorShellResource& State, f64 FrameDeltaSec) {
    NextGitReadInSec -= FrameDeltaSec;
    if (NextGitReadInSec > 0.0) {
        return;
    }
    NextGitReadInSec = 1.0;
    const std::string Scenes =
        Editor.RuntimePtr->GetVfs().ResolveMountedWritePath(std::format("{}://scenes/", GetNewFileMount()));
    const std::optional<GitCheckout> Checkout = ReadGitCheckout(platform::Utf8ToPath(Scenes));
    State.GitStatus = Checkout ? "editor.text" : "editor.git.not_connected";
    State.GitCheckout = Checkout ? std::format("{} / {}", Checkout->Repository, Checkout->Branch) : std::string();
    State.GitStatusStyle = Checkout ? "editor_body" : "editor_muted";
    State.GitIconStyle = Checkout ? "editor_icon_play" : "editor_icon_muted";
}

void EditorSession::ImplState::UpdateShellState(f64 FrameDeltaSec) {
    EditorShellResource& State = Editor.Shell.GetResource();
    MenuOpen = Editor.Shell.IsMenuOpen();
    // Refresh menu labels and actions only while a menu is open; UiList skips closed menu popups and unselected
    // tab pages automatically.
    if (MenuOpen) {
        UpdateMenus(State);
    }
    ReadOpenEffect();
    if (Effect.IsOpen()) {
        Outliner.Update(Effect);
        UpdateEffectRows();
    } else {
        Outliner.Update();
        Details.Update();
    }
    EnvironmentMixer.Update(Details.GetSearch(), Details.GetSections());
    ProjectSettings.Update();
    UpdateOpenValue();
    // Runtime keeps the frame history independently of the graph's lifetime.
    const core::StringId Tool = Editor.Shell.GetSelectedTab("tools");
    if (Tool == "timeline"_id) {
        const world::EntityId Sequence = FindTimelineSequence();
        Timeline.Update(
            Sequence.IsValid() ? DescribeSequenceTimeline(Sequence) : DescribeRewindTimeline(),
            Editor.Shell.GetResource<EditorTimelineResource>()
        );
        if (const std::optional<TimelineRequest> Seek = Timeline.TakeSeek()) {
            RunTimelineRequest(*Seek);
        }
    } else if (Tool == "profiler"_id) {
        constexpr f32 PagePaddingPixels = 12.0f;
        const std::optional<ui::UiNodeRect> Graph = Editor.Shell.FindNode("frame_graph");
        const std::optional<ui::UiNodeRect> Region = Graph.has_value() ? Graph : Editor.Shell.FindNode("tools");
        const f32 GraphWidthPixels = Graph.has_value() ? Graph->SizePixels.x
            : Region.has_value()                       ? std::max(0.0f, Region->SizePixels.x - PagePaddingPixels)
                                                       : 0.0f;
        Performance.Update(GraphWidthPixels, PointerDown && Editor.Shell.IsPointerOn("frame_graph"));
    }
    UpdateViewportHint();
    UpdateGitStatus(State, FrameDeltaSec);
    Dialog.AdvanceTime(FrameDeltaSec);
    // It waits under a dialog that renders pictures itself.
    if (ContentBrowser != nullptr && !Dialog.ShowsTiles()) {
        ShowFailure(ContentBrowser->Update(Tool == "content_browser"_id, FrameDeltaSec));
    }
    if (ChatPanel != nullptr) {
        ChatPanel->Update(Editor.Shell.FindNode("page_ai_chat").has_value(), MakeChatContext());
    }
    UpdateDialog();
    PreferencesWindow.Update();
    HelpWindow.Update();
    UpdateGizmoTools(State);

    const EditorPlayState Play = CurrentPlayState();
    const bool Running = Play == EditorPlayState::Playing;
    State.PlayIcon = Running ? "editor.icon.pause" : "editor.icon.play";
    State.PlayTip = Running ? "editor.tip.pause" : "editor.tip.play";
    State.PlayKeys = Editor.DescribeKey(ShortcutCommand::TogglePause);
    State.StopKeys = Editor.DescribeKey(ShortcutCommand::StopPlay);
    State.StepKeys = Editor.DescribeKey(ShortcutCommand::StepOneTick);
    State.StepBackKeys = Editor.DescribeKey(ShortcutCommand::StepBackOneTick);
    State.SaveKeys = Editor.DescribeKey(ShortcutCommand::SaveScene);
    State.UndoKeys = Editor.DescribeKey(ShortcutCommand::Undo);
    State.RedoKeys = Editor.DescribeKey(ShortcutCommand::Redo);
    const bool Recording = IsRecording();
    State.CaptureKeys = Editor.DescribeKey(ShortcutCommand::CaptureViewport);
    State.RecordKeys = Editor.DescribeKey(ShortcutCommand::ToggleRecording);
    State.RecordIcon = Recording ? "editor.icon.record_stop" : "editor.icon.record";
    State.RecordIconStyle = Recording ? "editor_icon_recording" : "editor_icon";
    State.RecordTip = Recording ? "editor.tip.record_stop" : "editor.tip.record";
    State.UndoDisabled = !CanRunCommand(ShortcutCommand::Undo);
    State.RedoDisabled = !CanRunCommand(ShortcutCommand::Redo);
    State.StopDisabled = !CanStop();
    switch (Play) {
        case EditorPlayState::Editing:
            State.PlayState = "editor.state.editing";
            State.PlayStateStyle = "editor_muted";
            break;
        case EditorPlayState::Playing:
            State.PlayState = "editor.state.playing";
            State.PlayStateStyle = "editor_playing";
            break;
        case EditorPlayState::Paused:
            State.PlayState = "editor.state.paused";
            State.PlayStateStyle = "editor_paused";
            break;
    }
    State.StatusButtonsShown = !State.BottomPanelShown;
    const usize FileProblems = Editor.RuntimePtr->GetFileProblems().size();
    State.FileProblemsShown = FileProblems > 0u;
    State.FileProblems = Editor.Translate("editor.status.file_problems", {{"count", FileProblems}});
    State.Status = Editor.GetStatus();
    State.StatusStyle = Editor.IsStatusError() ? "editor_error" : "editor_muted";
    const auto AddStatus = [&State](std::string_view Part) {
        State.Status += State.Status.empty() ? "" : "  |  ";
        State.Status += Part;
    };
    if (Recording) {
        AddStatus(Editor.Translate(
            "editor.status.recording",
            {{"seconds", std::format("{:.0f}", Editor.Commands->GetRecorder().GetRecordedSec())},
             {"limit", agent::MaxRecordingSec}}
        ));
    }
    if (const char* ModeBadge = GetVisualizationModeBadge(*Editor.RuntimePtr); ModeBadge[0] != '\0') {
        AddStatus(Editor.Translate("editor.status.view_mode", {{"mode", ModeBadge}}));
    }
    if (Editor.RuntimePtr->GetPlaySpeed() != 1.0) {
        AddStatus(Editor.Translate(
            "editor.status.play_speed",
            {{"speed", std::format("{:.2g}", Editor.RuntimePtr->GetPlaySpeed())}}
        ));
    }
    if (Editor.RuntimePtr->IsSceneGameModuleMismatched()) {
        AddStatus(Editor.Translate(
            "editor.status.module_missing",
            {{"module", Editor.RuntimePtr->GetWorld().GetRequiredGameModule()}}
        ));
    }
}

}  // namespace plana::editor
