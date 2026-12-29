//! The rows of every menu, and the list of all commands to search in.

use plana_agent::test_guests::MOST_PEOPLE;
use plana_core::json_object;
use plana_core::string_id::StringId;
use plana_ui::resources::UiRequestedAction;

use crate::commands::{can_run_command, run_command};
use crate::content_kind::{describe_file_name, find_content_kind};
use crate::context::{EditorContext, EditorTask};
use crate::dialogs::{DialogChoice, LoadScene, SavePath, pick_files_to_import};
use crate::my_games::{FolderTask, GameFolderDialog, find_opened_game};
use crate::panels::Details;
use crate::panels::Panels;
use crate::shell_view::{EditorMenuItem, EditorShell};
use crate::shortcuts::{SHORTCUTS, ShortcutCommand};
use crate::viewport::{list_create_rows, list_show_rows, list_snap_rows, list_visualization_rows};

pub(crate) struct MenuRow {
    pub item: EditorMenuItem,
    pub run: EditorTask,
}

impl MenuRow {
    pub fn new(label: &str, run: impl FnOnce(&mut EditorContext, &mut Panels) + 'static) -> Self {
        Self {
            item: EditorMenuItem {
                label: StringId::new(label),
                ..EditorMenuItem::default()
            },
            run: Box::new(run),
        }
    }
    fn of_command(cx: &EditorContext, label: &str, command: ShortcutCommand) -> Self {
        let mut row = Self::new(label, move |cx, panels| run_command(cx, panels, command));
        let keys = cx.preferences.keys.find_chord(command);
        row.item.keys = keys.map(|keys| keys.to_string()).unwrap_or_default();
        row.item.disabled = !can_run_command(cx, command);
        row
    }
    /// One of several rows with the same label: `key` names what it is about, which it shows as `text`.
    pub fn about(mut self, key: String, text: String) -> Self {
        self.item.key = key;
        self.item.text = text;
        self
    }
    /// A line above it.
    fn starts_group(mut self) -> Self {
        self.item.group_start = true;
        self
    }
    fn disabled(mut self, disabled: bool) -> Self {
        self.item.disabled = disabled;
        self
    }
}

struct Menu {
    /// The node of its rows in the screens.
    list: &'static str,
    /// String key, for the list of all commands. `None` for one that a right click opens, whose rows are elsewhere too.
    name: Option<&'static str>,
    shown: fn(&mut EditorShell) -> &mut Vec<EditorMenuItem>,
    list_rows: fn(&EditorContext) -> Vec<MenuRow>,
}

const MENUS: &[Menu] = &[
    Menu {
        list: "file_rows",
        name: Some("editor.menu.file"),
        shown: |shell| &mut shell.file_menu,
        list_rows: list_file_rows,
    },
    Menu {
        list: "edit_rows",
        name: Some("editor.menu.edit"),
        shown: |shell| &mut shell.edit_menu,
        list_rows: list_edit_rows,
    },
    Menu {
        list: "create_rows",
        name: Some("editor.menu.create"),
        shown: |shell| &mut shell.create_menu,
        list_rows: list_create_rows,
    },
    Menu {
        list: "view_rows",
        name: Some("editor.menu.view"),
        shown: |shell| &mut shell.view_menu,
        list_rows: list_view_rows,
    },
    Menu {
        list: "visualization_rows",
        name: Some("editor.menu.visualization"),
        shown: |shell| &mut shell.visualization_menu,
        list_rows: list_visualization_rows,
    },
    Menu {
        list: "show_rows",
        name: Some("editor.menu.show"),
        shown: |shell| &mut shell.show_menu,
        list_rows: list_show_rows,
    },
    Menu {
        list: "window_rows",
        name: Some("editor.menu.window"),
        shown: |shell| &mut shell.window_menu,
        list_rows: list_window_rows,
    },
    Menu {
        list: "help_rows",
        name: Some("editor.menu.help"),
        shown: |shell| &mut shell.help_menu,
        list_rows: list_help_rows,
    },
    Menu {
        list: "play_options_rows",
        name: Some("editor.menu.play"),
        shown: |shell| &mut shell.play_options_menu,
        list_rows: list_play_options_rows,
    },
    Menu {
        list: "snap_rows",
        name: Some("editor.menu.snap"),
        shown: |shell| &mut shell.snap_menu,
        list_rows: list_snap_rows,
    },
    Menu {
        list: "selected_rows",
        name: None,
        shown: |shell| &mut shell.selected_menu,
        list_rows: list_selected_rows,
    },
    Menu {
        list: "content_rows",
        name: None,
        shown: |shell| &mut shell.content_menu,
        list_rows: list_content_rows,
    },
];

const PAGES: [(&str, &str); 9] = [
    ("editor.panel.outliner", "page_outliner"),
    ("editor.panel.details", "page_details"),
    ("editor.panel.env_mixer", "page_env_mixer"),
    ("editor.panel.ai_chat", "page_ai_chat"),
    ("editor.panel.content_browser", "page_content_browser"),
    ("editor.panel.output_log", "page_output_log"),
    ("editor.panel.changes", "page_changes"),
    ("editor.panel.timeline", "page_timeline"),
    ("editor.panel.profiler", "page_profiler"),
];

/// Added ping and jitter in milliseconds, and lost packets in percent. The two worse ones are like Unreal's Average and Bad.
const TESTED_LINES: [[u16; 3]; 3] = [[0, 0, 0], [50, 10, 1], [100, 30, 5]];

fn list_file_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let mut rows = vec![
        MenuRow::new("editor.item.load_scene", |cx, _| cx.open_dialog(LoadScene)),
        MenuRow::new("editor.item.new_scene", |cx, _| cx.make_new_scene()),
        MenuRow::of_command(cx, "editor.item.save_scene", ShortcutCommand::SaveScene)
            .starts_group(),
        MenuRow::new("editor.item.save_scene_as", |cx, _| {
            cx.open_dialog(SavePath::new(None));
        }),
        MenuRow::new("editor.item.import", |cx, _| pick_files_to_import(cx)).starts_group(),
        MenuRow::new("editor.item.new_game", |cx, _| {
            cx.open_dialog(GameFolderDialog::new(FolderTask::MakeGame));
        })
        .disabled(cx.program_start.is_none())
        .starts_group(),
        MenuRow::new("editor.item.open_game", |cx, _| {
            cx.open_dialog(GameFolderDialog::new(FolderTask::OpenGame));
        })
        .disabled(cx.program_start.is_none()),
        MenuRow::new("editor.item.package_game", |cx, _| {
            cx.open_dialog(GameFolderDialog::new(FolderTask::PackageGame));
        })
        .disabled(find_opened_game(cx).is_none()),
        MenuRow::of_command(cx, "editor.item.reload_all", ShortcutCommand::ReloadAll)
            .starts_group(),
    ];
    let recent = cx.recent_scenes();
    let names: Vec<_> = recent
        .iter()
        .map(|scene| describe_file_name(scene).to_owned())
        .collect();
    rows.extend(recent.into_iter().enumerate().map(|(place, scene)| {
        let name = describe_file_name(&scene);
        let alike = names.iter().filter(|other| *other == name).count();
        let text = if alike > 1 { &scene } else { name };
        let (key, text) = (scene.clone(), text.to_owned());
        let mut row = MenuRow::new("editor.item.recent_scene", move |cx, _| {
            cx.pick_scene(&scene);
        })
        .about(key, text);
        row.item.group_start = place == 0;
        row
    }));
    rows.push(MenuRow::new("editor.item.exit", |cx, _| cx.ask_to_quit()).starts_group());
    rows
}

fn list_selected_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let has_selected = cx.has_selected();
    let is_prefab_open = cx.runtime().find_open_prefab_root().is_some();
    let mut rows: Vec<_> = [
        ("editor.item.rename", ShortcutCommand::RenameSelected),
        ("editor.item.cut", ShortcutCommand::CutSelected),
        ("editor.item.copy", ShortcutCommand::CopySelected),
        ("editor.item.paste", ShortcutCommand::PasteCopied),
        ("editor.item.duplicate", ShortcutCommand::DuplicateSelected),
        ("editor.item.delete", ShortcutCommand::DeleteSelected),
        (
            "editor.item.focus_selected",
            ShortcutCommand::FocusSelection,
        ),
        ("editor.item.snap_to_floor", ShortcutCommand::SnapToFloor),
        ("editor.item.hide_selected", ShortcutCommand::ToggleHidden),
    ]
    .into_iter()
    .map(|(label, command)| MenuRow::of_command(cx, label, command))
    .collect();
    rows.extend([
        MenuRow::new("editor.item.add_component", |cx, _| {
            Details::ask_for_component(cx);
        })
        .disabled(!has_selected && cx.effect.is_none())
        .starts_group(),
        MenuRow::new("editor.item.make_prefab", |cx, _| {
            cx.make_prefab_of_selected();
        })
        .disabled(!has_selected || is_prefab_open),
        MenuRow::new("editor.item.unpack_prefab", |cx, _| cx.unpack_selected())
            .disabled(cx.find_unpackable().is_none()),
    ]);
    rows
}

pub(crate) fn make_new_effect_row() -> MenuRow {
    let row = MenuRow::new("editor.item.new_effect", |cx, _| {
        cx.ask_for_new_effect();
    });
    row.starts_group()
}

/// Of the file picked in the Content Browser.
fn list_content_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let picked = cx.desk.picked_file.clone().unwrap_or_default();
    let kind = find_content_kind(&picked);
    let (opened, placed) = (picked.clone(), picked.clone());
    vec![
        MenuRow::new("editor.item.open_file", move |cx, _| cx.open_file(&opened))
            .disabled(kind.is_none_or(|kind| !kind.opens)),
        MenuRow::new("editor.item.place_file", move |cx, _| {
            if let Some(place) = cx.find_place_in_view_center() {
                cx.place_content(&placed, place);
            }
        })
        .disabled(kind.is_none_or(|kind| !kind.places)),
        MenuRow::new("editor.item.copy_path", move |cx, _| {
            let clipboard = cx.runtime_mut().platform();
            clipboard.set_clipboard_text(&picked);
            cx.say_with("editor.status.path_copied", [("path", picked.into())]);
        })
        .disabled(kind.is_none()),
        make_new_effect_row(),
    ]
}

fn list_edit_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let mut rows = vec![
        MenuRow::of_command(cx, "editor.item.undo", ShortcutCommand::Undo),
        MenuRow::of_command(cx, "editor.item.redo", ShortcutCommand::Redo),
    ];
    let mut of_selected = list_selected_rows(cx);
    of_selected[0].item.group_start = true;
    rows.append(&mut of_selected);
    rows.extend([
        MenuRow::new("editor.item.make_prefab_variant", |cx, _| {
            cx.make_variant_of_selected();
        })
        .disabled(cx.find_variant_base().is_none()),
        MenuRow::of_command(cx, "editor.item.select_all", ShortcutCommand::SelectAll)
            .starts_group(),
        MenuRow::new("editor.item.deselect", |cx, _| cx.select_none())
            .disabled(!cx.has_selected() && cx.selected_emitter().is_none()),
        MenuRow::of_command(
            cx,
            "editor.item.preferences",
            ShortcutCommand::OpenPreferences,
        )
        .starts_group(),
        MenuRow::of_command(
            cx,
            "editor.panel.project_settings",
            ShortcutCommand::OpenProjectSettings,
        ),
    ]);
    rows
}

fn list_view_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let row = |label, command| MenuRow::of_command(cx, label, command);
    let has_no_view = !cx.has_selected() || !cx.is_viewer_camera_used();
    vec![
        row("editor.item.immersive", ShortcutCommand::ToggleImmersive).starts_group(),
        row(
            "editor.item.view_perspective",
            ShortcutCommand::ViewPerspective,
        )
        .starts_group(),
        row("editor.item.view_top", ShortcutCommand::ViewTop),
        row("editor.item.view_front", ShortcutCommand::ViewFront),
        row("editor.item.view_side", ShortcutCommand::ViewSide),
        MenuRow::new("editor.item.view_from_selected", |cx, _| {
            cx.view_from_selected();
        })
        .disabled(has_no_view)
        .starts_group(),
        MenuRow::new("editor.item.move_to_view", |cx, _| {
            cx.move_selected_to_view();
        })
        .disabled(has_no_view),
        row(
            "editor.item.capture_viewport",
            ShortcutCommand::CaptureViewport,
        )
        .starts_group(),
        row(
            if cx.commands.is_filming() {
                "editor.item.stop_recording"
            } else {
                "editor.item.record_viewport"
            },
            ShortcutCommand::ToggleRecording,
        ),
    ]
}

fn list_window_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let pages = PAGES.iter().map(|(label, page)| {
        MenuRow::new(label, |cx, _| cx.shell.select_page(page)).disabled(!cx.shell.has_node(page))
    });
    let mut rows: Vec<_> = pages.collect();
    let new_chat = MenuRow::of_command(cx, "editor.item.new_ai_chat", ShortcutCommand::NewAiChat);
    rows.push(new_chat.starts_group());
    rows
}

fn list_help_rows(cx: &EditorContext) -> Vec<MenuRow> {
    vec![
        MenuRow::of_command(cx, "editor.item.engine_help", ShortcutCommand::ShowHelp),
        MenuRow::of_command(
            cx,
            "editor.item.search_commands",
            ShortcutCommand::SearchCommands,
        ),
    ]
}

fn list_play_options_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let mut normal = MenuRow::new("editor.item.normal_speed", |cx, _| cx.set_play_speed(1.0));
    normal.item.checked = cx.runtime().play_speed() == 1.0;
    let mut rows = vec![
        MenuRow::of_command(cx, "editor.item.slower", ShortcutCommand::PlaySlower),
        MenuRow::of_command(cx, "editor.item.faster", ShortcutCommand::PlayFaster),
        normal,
    ];
    rows.extend((1..=MOST_PEOPLE).map(|people| {
        let label = if people == 1 {
            "editor.item.play_alone"
        } else {
            "editor.item.play_with_people"
        };
        let row = MenuRow::new(label, move |cx, _| {
            cx.run("multiplayer_set_people", &json_object! { "people": people });
        });
        let mut row = row.about(people.to_string(), people.to_string());
        row.item.checked = cx.commands.people_of_play() == people;
        row.item.group_start = people == 1;
        row
    }));
    rows.extend(TESTED_LINES.iter().enumerate().map(|(place, line)| {
        let [ping_ms, jitter_ms, loss_percent] = line.map(f64::from);
        let label = if place == 0 {
            "editor.item.line_as_it_is"
        } else {
            "editor.item.line_worse"
        };
        let row = MenuRow::new(label, move |cx, _| {
            let line = json_object! {
                "ping_ms": ping_ms, "jitter_ms": jitter_ms, "loss_percent": loss_percent,
            };
            cx.run("multiplayer_set_line", &line);
        });
        let text = format!("{ping_ms} ms, {loss_percent}%");
        let mut row = row.about(place.to_string(), text);
        let shown_ms = cx.runtime().line_conditions().latency_sec * 2.0 * 1000.0;
        row.item.checked = (shown_ms - ping_ms).abs() < 0.5;
        row.item.group_start = place == 0;
        row
    }));
    rows
}

/// The UI builds nothing of a closed menu, so only an open one needs its rows.
pub(crate) fn update_menus(cx: &mut EditorContext) {
    if !cx.shell.is_menu_open() {
        return;
    }
    for menu in MENUS {
        let items = (menu.list_rows)(cx).into_iter().map(|row| row.item);
        *(menu.shown)(cx.shell.view()) = items.collect();
    }
}

pub(crate) fn run_menu_row(cx: &mut EditorContext, panels: &mut Panels, asked: &UiRequestedAction) {
    let Some(row) = asked.row else {
        return;
    };
    let Some(menu) = MENUS
        .iter()
        .find(|menu| row.list == Some(StringId::new(menu.list)))
    else {
        return;
    };
    let clicked = (menu.shown)(cx.shell.view())
        .get(row.item as usize)
        .cloned();
    // A list such as that of the recent scenes may have changed since it was shown.
    let is_clicked = |row: &MenuRow| {
        let mut shown = clicked.iter();
        shown.any(|item| item.label == row.item.label && item.key == row.item.key)
    };
    let row = (menu.list_rows)(cx).into_iter().find(is_clicked);
    if let Some(row) = row.filter(|row| !row.item.disabled) {
        (row.run)(cx, panels);
    }
}

pub(crate) fn list_command_choices(cx: &EditorContext) -> Vec<DialogChoice> {
    let mut choices = Vec::new();
    for menu in MENUS {
        let Some(name) = menu.name else {
            continue;
        };
        let name = cx.text(name);
        for row in (menu.list_rows)(cx) {
            if !row.item.disabled {
                choices.push(DialogChoice {
                    label: format!("{name}: {}", cx.shell.menu_item_text(&row.item)),
                    detail: row.item.keys,
                    tile: None,
                    run: row.run,
                });
            }
        }
    }
    // What only a button of the Main Toolbar or a key does. A menu row shows the key of its command.
    for (place, shortcut) in SHORTCUTS.iter().enumerate() {
        let Some(keys) = cx.preferences.keys.chord(place) else {
            continue;
        };
        let keys = keys.to_string();
        let command = shortcut.command;
        let is_listed = choices.iter().any(|choice| choice.detail == keys);
        if is_listed || shortcut.works_in_dialog || !can_run_command(cx, command) {
            continue;
        }
        choices.push(DialogChoice {
            label: cx.text(&shortcut.action_key()),
            detail: keys,
            tile: None,
            run: Box::new(move |cx, panels| run_command(cx, panels, command)),
        });
    }
    choices
}
