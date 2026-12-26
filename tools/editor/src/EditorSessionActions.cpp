#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "EditorSessionState.h"
#include "plana/core/Assert.h"

namespace plana::editor {

namespace {

constexpr std::array<std::pair<core::StringId, ShortcutCommand>, 11> ToolbarButtons = {{
    {"editor.save"_id, ShortcutCommand::SaveScene},
    {"editor.undo"_id, ShortcutCommand::Undo},
    {"editor.redo"_id, ShortcutCommand::Redo},
    {"editor.gizmo_move"_id, ShortcutCommand::GizmoMove},
    {"editor.gizmo_rotate"_id, ShortcutCommand::GizmoRotate},
    {"editor.gizmo_scale"_id, ShortcutCommand::GizmoScale},
    {"editor.play_pause"_id, ShortcutCommand::TogglePause},
    {"editor.stop"_id, ShortcutCommand::StopPlay},
    {"editor.step"_id, ShortcutCommand::StepOneTick},
    {"editor.capture"_id, ShortcutCommand::CaptureViewport},
    {"editor.record"_id, ShortcutCommand::ToggleRecording},
}};

constexpr std::array<std::pair<core::StringId, std::string_view>, 6> BottomPanelButtons = {{
    {"editor.bottom_panel_ai_chat"_id, "page_ai_chat"},
    {"editor.bottom_panel_content_browser"_id, "page_content_browser"},
    {"editor.bottom_panel_output_log"_id, "page_output_log"},
    {"editor.bottom_panel_changes"_id, "page_changes"},
    {"editor.bottom_panel_timeline"_id, "page_timeline"},
    {"editor.bottom_panel_profiler"_id, "page_profiler"},
}};

}  // namespace

void EditorSession::ImplState::Handle(core::StringId Name, ActionHandler Run) {
    [[maybe_unused]] const bool Added = ActionHandlers.emplace(Name, std::move(Run)).second;
    PLANA_ASSERT(Added, "Two handlers for the Editor action '{}'", Name.GetText());
}

void EditorSession::ImplState::Handle(std::span<const core::StringId> Names, const ActionHandler& Run) {
    for (const core::StringId Name : Names) {
        Handle(Name, Run);
    }
}

void EditorSession::ImplState::RegisterActions() {
    using Action = ui::UiRequestedAction;
    ActionHandlers.clear();
    RegisterMenuActions();
    for (const auto& [Name, Command] : ToolbarButtons) {
        Handle(Name, [this, Command](const Action&) {
            RunCommand(Command);
        });
    }
    for (const auto& [Name, Page] : BottomPanelButtons) {
        Handle(Name, [this, Page](const Action&) {
            Editor.Shell.SelectPage(Page);
        });
    }
    Handle("editor.bottom_panel_hide"_id, [this](const Action&) {
        Editor.Shell.GetResource().BottomPanelShown = false;
    });
    Handle("editor.gizmo_axes"_id, [this](const Action&) {
        Handles.LocalAxes = !Handles.LocalAxes;
    });
    Handle("editor.gizmo_snap"_id, [this](const Action&) {
        SnapOn = !SnapOn;
    });
    Handle("editor.drop_prefab"_id, [this](const Action& Asked) {
        DropFileOnViewport(Asked.Text);
    });
    Handle("editor.preferences_open"_id, [this](const Action&) {
        ShowWindow(EditorWindow::Preferences);
    });
    Handle("editor.window_close"_id, [this](const Action&) {
        ShowWindow(EditorWindow::None);
    });
    RegisterOutlinerActions();
    Handle("editor.open_prefab"_id, [this](const Action&) {
        OpenSelectedPrefab();
    });
    Handle("editor.add_component"_id, [this](const Action&) {
        OpenForSelected(EditorDialog::AddComponent);
    });
    Handle("editor.details_search"_id, [this](const Action& Asked) {
        Details.SetSearch(Asked.Text);
    });
    Handle(FieldRowActions, [this](const Action& Asked) {
        if (Asked.List == "preference_rows"_id) {
            PreferencesWindow.RunRowAction(Asked);
        } else {
            RunFieldRowAction(Asked);
        }
    });
    Handle(ValueEditor::Actions, [this](const Action& Asked) {
        EditOpenValue(Asked);
    });
    Handle(DialogPanel::Actions, [this](const Action& Asked) {
        RunDialogAction(Asked);
    });
    Handle(PreferencesPanel::Actions, [this](const Action& Asked) {
        PreferencesWindow.RunAction(Asked);
    });
    Handle(ProjectSettingsPanel::Actions, [this](const Action& Asked) {
        ProjectSettings.RunAction(Asked);
    });
    Handle(HelpPanel::Actions, [this](const Action& Asked) {
        HelpWindow.RunAction(Asked);
    });
    Handle(PerformancePanel::Actions, [this](const Action& Asked) {
        Performance.RunAction(Asked);
    });
    Handle(ContentBrowserPanel::Actions, [this](const Action& Asked) {
        ContentBrowser->RunAction(Asked);
    });
    Handle(AiChatPanel::Actions, [this](const Action& Asked) {
        ChatPanel->RunAction(Asked, MakeChatContext());
    });
    Handle("editor.chat_undo"_id, [this](const Action&) {
        if (ChatPanel->GetUndo().ListFiles().empty()) {
            ChatPanel->UndoLastReply();
        } else {
            OpenDialog(EditorDialog::UndoReply);
        }
    });
    Handle("editor.chat_agent"_id, [this](const Action&) {
        OpenDialog(EditorDialog::PickAgent);
    });
    Handle("editor.chat_mode"_id, [this](const Action&) {
        OpenDialog(EditorDialog::PickChatMode);
    });
    Handle("editor.chat_new"_id, [this](const Action&) {
        AskForNewChat(std::nullopt);
    });
    Handle(OutputLogPanel::Actions, [this](const Action& Asked) {
        OutputLog.RunAction(Asked);
    });
    Handle(TimelinePanel::Actions, [this](const Action& Asked) {
        if (const std::optional<TimelineRequest> Request = Timeline.RunAction(Asked)) {
            RunTimelineRequest(*Request);
        }
    });
    Handle(ChangesPanel::Actions, [this](const Action& Asked) {
        if (Asked.Action == "editor.changes_save"_id && Editor.RuntimePtr->GetLoadedScenePath().empty() &&
            UnsavedChanges.FindEntity(Asked).has_value()) {
            OpenDialog(EditorDialog::SavePath);
            return;
        }
        UnsavedChanges.RunAction(Asked);
    });
    Handle("editor.changes_pick"_id, [this](const Action& Asked) {
        if (const std::optional<core::Uuid> Entity = UnsavedChanges.FindEntity(Asked)) {
            const world::World& World = Editor.RuntimePtr->GetWorld();
            if (const world::EntityId Picked = World.FindEntityByUuid(*Entity); World.IsAlive(Picked)) {
                Editor.Selection.Set(Picked);
            } else {
                Editor.ShowStatus(Editor.Translate("editor.changes.is_deleted"));
            }
        }
    });
}

void EditorSession::ImplState::RegisterMenuActions() {
    static constexpr std::array<std::pair<core::StringId, ShellMenu>, static_cast<usize>(ShellMenu::Count)> Menus = {{
        {"editor.file_menu"_id, ShellMenu::File},
        {"editor.edit_menu"_id, ShellMenu::Edit},
        {"editor.create_menu"_id, ShellMenu::Create},
        {"editor.view_menu"_id, ShellMenu::View},
        {"editor.visualization"_id, ShellMenu::Visualization},
        {"editor.show"_id, ShellMenu::Show},
        {"editor.window_menu"_id, ShellMenu::Window},
        {"editor.help_menu"_id, ShellMenu::Help},
        {"editor.play_options_menu"_id, ShellMenu::PlayOptions},
        {"editor.snap_menu"_id, ShellMenu::Snap},
    }};
    for (const auto& [Name, Menu] : Menus) {
        Handle(Name, [&Rows = ShellMenus[static_cast<usize>(Menu)]](const ui::UiRequestedAction& Asked) {
            if (Asked.Item.has_value() && *Asked.Item < Rows.size()) {
                Rows[*Asked.Item].Run();
            }
        });
    }
}

// The rows of the Outliner are emitters while a particle effect is open.
void EditorSession::ImplState::RegisterOutlinerActions() {
    using Action = ui::UiRequestedAction;
    Handle(OutlinerPanel::Actions, [this](const Action& Asked) {
        Outliner.RunAction(Asked);
    });
    Handle("editor.deselect"_id, [this](const Action&) {
        Editor.Selection.Clear();
        Effect.SelectedEmitter.clear();
    });
    Handle("editor.attach_entity"_id, [this](const Action& Asked) {
        const EditorEntityItem* const Parent = Outliner.FindRow(Asked);
        AttachEntities(Asked.Text, Parent != nullptr ? Parent->Target.Id : core::Uuid{});
    });
    Handle("editor.toggle_visibility"_id, [this](const Action& Asked) {
        const EditorEntityItem* const Row = Outliner.FindRow(Asked);
        if (Row == nullptr) {
            return;
        }
        if (Effect.IsOpen()) {
            ToggleEmitter(Row->Name);
        } else {
            Outliner.ToggleVisibility(*Row);
        }
    });
    Handle("editor.select_entity"_id, [this](const Action& Asked) {
        const EditorEntityItem* const Row = Outliner.FindRow(Asked);
        if (Row == nullptr) {
            return;
        }
        if (Effect.IsOpen()) {
            Effect.SelectedEmitter = Row->Name == Effect.SelectedEmitter ? std::string() : Row->Name;
        } else {
            Outliner.SelectRow(*Asked.Item, PressKeys);
        }
    });
}

}  // namespace plana::editor
