#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "ViewMenu.h"
#include "plana/platform/InputActionMap.h"

namespace plana::editor {

namespace {

constexpr std::string_view EngineLocalScenePrefix = "engine://local/scenes/";
constexpr std::string_view GameLocalScenePrefix = "game://local/scenes/";
constexpr std::string_view KeysRow = "engine://ui/editor/report_rows/keys.ui.json";

[[nodiscard]] bool IsLocalScenePath(std::string_view Path) noexcept {
    return Path.starts_with(EngineLocalScenePrefix) || Path.starts_with(GameLocalScenePrefix);
}

}  // namespace

ShellMenuRow EditorSession::ImplState::CommandRow(const char* Label, ShortcutCommand Command, bool GroupStart) {
    return ShellMenuRow{
        .Item = EditorMenuItem{.Label = Label, .Keys = ShortcutLabel(Command), .GroupStart = GroupStart},
        .Run = [this, Command] {
            RunCommand(Command);
        },
    };
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListSceneRows() {
    return {
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.new_scene"},
            .Run =
                [this] {
                    if (!InvokeAsPerson("scene_clear", {{"scene_name", "empty"}})) {
                        return;
                    }
                    PauseIfEditorStart();
                    SetScenePathText("engine://scenes/untitled.scene.json");
                    StatusBanner = "Created new empty scene";
                    SelectedEntity = {};
                    InitialSelectionDone = false;
                },
        },
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.load_from_path"},
            .Run =
                [this] {
                    OpenDialog(EditorDialog::LoadPath);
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
        CommandRow("editor.item.reload_all", ShortcutCommand::ReloadAll, true),
    };
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListLoadSceneRows() {
    std::vector<ShellMenuRow> Rows;
    const std::string_view CurrentPath(ScenePathBuffer.data());
    bool LocalStarted = false;
    for (const std::string& ScenePath : LoadableScenes) {
        const bool Local = IsLocalScenePath(ScenePath);
        Rows.push_back(
            ShellMenuRow{
                .Item =
                    EditorMenuItem{
                        .Label = "editor.text",
                        .Text = ScenePath,
                        .Checked = ScenePath == CurrentPath,
                        .GroupStart = Local && !LocalStarted,
                    },
                .Run = [this, ScenePath] {
                    PickSceneFromMenu(ScenePath);
                },
            }
        );
        LocalStarted = LocalStarted || Local;
    }
    if (Rows.empty()) {
        Rows.push_back(ShellMenuRow{.Item = EditorMenuItem{.Label = "editor.item.no_scenes"}, .Run = [] {}});
    }
    std::string_view ShownProject;
    for (const GameProjectScene& Other : OtherProjectScenes) {
        Rows.push_back(
            ShellMenuRow{
                .Item =
                    EditorMenuItem{
                        .Label = "editor.text",
                        .Text = std::format("{}: {}", Other.Project, Other.ScenePath),
                        .GroupStart = Other.Project != ShownProject,
                    },
                .Run = [this, Other] {
                    HandoffCandidateScene = Other.ScenePath;
                    HandoffCandidateModule = Other.Project;
                    OpenDialog(EditorDialog::Handoff);
                },
            }
        );
        ShownProject = Other.Project;
    }
    return Rows;
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListSimulationRows() {
    return {
        CommandRow(
            RuntimePtr->IsSimulationPaused() ? "editor.item.play" : "editor.item.pause",
            ShortcutCommand::TogglePause
        ),
        CommandRow("editor.item.stop", ShortcutCommand::StopPlay),
        CommandRow("editor.item.step", ShortcutCommand::StepOneTick),
        CommandRow("editor.item.slower", ShortcutCommand::PlaySlower, true),
        CommandRow("editor.item.faster", ShortcutCommand::PlayFaster),
        ShellMenuRow{
            .Item = EditorMenuItem{.Label = "editor.item.normal_speed", .Checked = RuntimePtr->GetPlaySpeed() == 1.0},
            .Run = [this] {
                (void)InvokeAsPerson("sim_set_speed", {{"speed", 1.0}});
            },
        },
    };
}

std::vector<ShellMenuRow> EditorSession::ImplState::ListPanelsRows() {
    std::vector<ShellMenuRow> Rows;
    Rows.reserve(ShellPages.size() + 2u);
    for (const ShellPage& Page : ShellPages) {
        Rows.push_back(
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = Page.Label},
                .Run = [this, Page] {
                    Shell.SelectPage(Page.Page);
                },
            }
        );
    }
    Rows.push_back(CommandRow("editor.item.new_ai_chat", ShortcutCommand::NewAiChat, true));
    Rows.push_back(CommandRow("editor.item.immersive", ShortcutCommand::ToggleImmersive));
    return Rows;
}

void EditorSession::ImplState::UpdateMenus(EditorShellResource& State) {
    ShellMenus[static_cast<usize>(ShellMenu::Scene)] = ListSceneRows();
    ShellMenus[static_cast<usize>(ShellMenu::LoadScene)] = ListLoadSceneRows();
    ShellMenus[static_cast<usize>(ShellMenu::Simulation)] = ListSimulationRows();
    ShellMenus[static_cast<usize>(ShellMenu::Visualization)] = ListVisualizationRows(*Commands);
    ShellMenus[static_cast<usize>(ShellMenu::Show)] = ListShowRows(*Commands);
    ShellMenus[static_cast<usize>(ShellMenu::Panels)] = ListPanelsRows();
    ShellMenus[static_cast<usize>(ShellMenu::Help)] = {
        CommandRow("editor.item.shortcuts", ShortcutCommand::ShowShortcuts)
    };

    const auto Items = [this](ShellMenu Menu) {
        std::vector<EditorMenuItem> Out;
        for (const ShellMenuRow& Row : ShellMenus[static_cast<usize>(Menu)]) {
            Out.push_back(Row.Item);
        }
        return Out;
    };
    State.SceneMenu = Items(ShellMenu::Scene);
    State.LoadSceneMenu = Items(ShellMenu::LoadScene);
    State.SimulationMenu = Items(ShellMenu::Simulation);
    State.VisualizationMenu = Items(ShellMenu::Visualization);
    State.ShowMenu = Items(ShellMenu::Show);
    State.PanelsMenu = Items(ShellMenu::Panels);
    State.HelpMenu = Items(ShellMenu::Help);
}

void EditorSession::ImplState::UpdateShellState() {
    EditorShellResource& State = Shell.GetResource();
    const bool WasOpen = MenuOpen;
    MenuOpen = Shell.IsMenuOpen();
    if (MenuOpen && !WasOpen) {
        LoadableScenes = ListLoadableScenes();
        OtherProjectScenes = ListOtherProjectScenes();
    }
    // Refresh menu labels and actions only while a menu is open; UiList skips closed menu popups and unselected
    // tab pages automatically.
    if (MenuOpen) {
        UpdateMenus(State);
    }
    UpdateHierarchyRows();
    UpdateInspectorRows();
    UpdateTuningRows();
    // Runtime keeps the frame history independently of the graph's lifetime.
    const core::StringId Tool = Shell.GetSelectedTab("tools");
    if (Tool == "diagnostics"_id) {
        UpdateDiagnosticsRows();
    } else if (Tool == "performance"_id) {
        constexpr f32 PagePaddingPixels = 12.0f;
        const std::optional<ui::UiNodeRect> Graph = Shell.FindNode("frame_graph");
        const std::optional<ui::UiNodeRect> Region = Graph.has_value() ? Graph : Shell.FindNode("tools");
        const f32 GraphWidthPixels = Graph.has_value() ? Graph->SizePixels.x
            : Region.has_value()                       ? std::max(0.0f, Region->SizePixels.x - PagePaddingPixels)
                                                       : 0.0f;
        Performance.Update(*RuntimePtr, GraphWidthPixels, State);
    }
    UpdateViewportHint();
    if (ContentBrowser != nullptr) {
        ContentBrowser->Update(Tool == "content_browser"_id, Shell);
    }
    if (ChatPanel != nullptr) {
        ChatPanel->Update(Shell.FindNode("page_ai_chat").has_value(), MakeChatContext(), Shell);
    }
    UpdateDialog();
    UpdateShortcutRows();

    const EditorPlayState Play = CurrentPlayState();
    const bool Running = Play == EditorPlayState::Playing;
    State.PlayIcon = Running ? "editor.icon.pause" : "editor.icon.play";
    State.PlayTip = Running ? "editor.tip.pause" : "editor.tip.play";
    State.PlayKeys = ShortcutLabel(ShortcutCommand::TogglePause);
    State.StopKeys = ShortcutLabel(ShortcutCommand::StopPlay);
    State.StepKeys = ShortcutLabel(ShortcutCommand::StepOneTick);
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
    State.Status = std::format("{}  |  Tick {}", StatusBanner, RuntimePtr->GetStats().SimTicksExecuted);
    if (const char* ModeBadge = GetVisualizationModeBadge(*RuntimePtr); ModeBadge[0] != '\0') {
        State.Status += std::format("  |  View: {}", ModeBadge);
    }
    if (RuntimePtr->GetPlaySpeed() != 1.0) {
        State.Status += std::format(
            "  |  Speed {:.2g}x ({}/{})",
            RuntimePtr->GetPlaySpeed(),
            ShortcutLabel(ShortcutCommand::PlaySlower),
            ShortcutLabel(ShortcutCommand::PlayFaster)
        );
    }
    if (RuntimePtr->IsSceneGameModuleMismatched()) {
        State.Status += std::format(
            "  |  Scene needs game module '{}' (interactions inactive in this executable)",
            RuntimePtr->GetWorld().GetRequiredGameModule()
        );
    }
}

void EditorSession::ImplState::RunShellAction(const ui::UiRequestedAction& Action) {
    static constexpr std::array<std::pair<core::StringId, ShellMenu>, 7> MenuActions = {{
        {"editor.scene_menu"_id, ShellMenu::Scene},
        {"editor.load_scene"_id, ShellMenu::LoadScene},
        {"editor.simulation_menu"_id, ShellMenu::Simulation},
        {"editor.visualization"_id, ShellMenu::Visualization},
        {"editor.show"_id, ShellMenu::Show},
        {"editor.panels_menu"_id, ShellMenu::Panels},
        {"editor.help_menu"_id, ShellMenu::Help},
    }};
    const auto& Entities = Shell.GetResource().Entities;
    if (Action.Action == "editor.deselect"_id) {
        SelectedEntity = {};
        InitialSelectionDone = true;
    } else if (
        Action.Action == "editor.select_entity"_id && Action.Item.has_value() && *Action.Item < Entities.size()
    ) {
        const world::EntityId Picked = RuntimePtr->GetWorld().Resolve(Entities[*Action.Item].Target);
        SelectedEntity = Picked == SelectedEntity ? world::EntityId{} : Picked;
        InitialSelectionDone = true;
    } else if (Action.Item.has_value()) {
        RunFieldRowAction(Action);
        Performance.RunAction(Action);
    }
    if (ChatPanel != nullptr) {
        ChatPanel->RunAction(Action, MakeChatContext(), Shell);
    }
    RunDialogAction(Action);
    if (Action.Action == "editor.shortcuts_close"_id) {
        ShowShortcuts = false;
    }
    if (ContentBrowser != nullptr) {
        ContentBrowser->RunAction(Action);
        if (Action.Action == "editor.drop_prefab"_id) {
            DropPrefabOnViewport(core::PrefabPath(Action.Text));
        }
    }
    if (Action.Action == "editor.play_pause"_id) {
        RunCommand(ShortcutCommand::TogglePause);
    } else if (Action.Action == "editor.stop"_id) {
        RunCommand(ShortcutCommand::StopPlay);
    } else if (Action.Action == "editor.step"_id) {
        RunCommand(ShortcutCommand::StepOneTick);
    }
    for (const auto& [Name, Menu] : MenuActions) {
        const std::vector<ShellMenuRow>& Rows = ShellMenus[static_cast<usize>(Menu)];
        if (Action.Action == Name && Action.Item.has_value() && *Action.Item < Rows.size()) {
            Rows[*Action.Item].Run();
        }
    }
}

void EditorSession::ImplState::UpdateShortcutRows() {
    EditorShellResource& State = Shell.GetResource();
    State.ShortcutsShown = ShowShortcuts;
    State.ShortcutRows.clear();
    if (!ShowShortcuts) {
        return;
    }
    std::string_view Group;
    for (const ShortcutInfo& Row :
         CollectShortcuts(RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>())) {
        if (Row.Group != Group) {
            Group = Row.Group;
            State.ShortcutRows.push_back(EditorReportItem{.Label = Row.Group, .Style = "editor_heading"});
        }
        State.ShortcutRows.push_back(
            EditorReportItem{.Template = std::string(KeysRow), .Label = Row.Keys, .Value = Row.Action}
        );
    }
}

}  // namespace plana::editor
