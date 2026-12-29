//! Menus, tooltips, tabs, splitters, drag and drop, and pictures that the program draws.

use plana_core::input::PointerShape;
use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::ui_draw::UiVertex;
use plana_ui::components::{
    InteractionRuntime, MenuRuntime, NodeArea, NodeRuntime, Panel, Tabs, UiInteraction,
    UiListRuntime,
};
use plana_ui::resources::{UiDirection, UiInput, UiInputResult, UiRequestedAction};
use plana_ui::{UiDrawing, UiImage};
use plana_world::ViewModel;

use crate::support::{TestUi, Watched, asked, at, id, pointer, read_labels, replaced};

const EDITOR: &str = r#"{
  "schema_version": 5,
  "screen": "editor",
  "entities": [
    {"name": "bar", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "600px", "height": "40px"}}},
    {"name": "scene_menu", "components": {
      "Node": {"width": "100px", "height": "40px"}, "Panel": {}, "Button": {"style": "button"},
      "Menu": {}, "ChildOf": {"parent": "bar"}}},
    {"name": "scene_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "scene_menu"}}},
    {"name": "save", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.save"},
      "ChildOf": {"parent": "scene_popup"}}},
    {"name": "recent", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "Menu": {},
      "ChildOf": {"parent": "scene_popup"}}},
    {"name": "recent_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "100%", "top": "0px", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 2},
      "ChildOf": {"parent": "recent"}}},
    {"name": "open_a", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.open_a"},
      "ChildOf": {"parent": "recent_popup"}}},
    {"name": "view_menu", "components": {
      "Node": {"width": "100px", "height": "40px"}, "Panel": {}, "Button": {"style": "button"},
      "Menu": {}, "ChildOf": {"parent": "bar"}}},
    {"name": "view_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "view_menu"}}},
    {"name": "grid", "components": {
      "Node": {"height": "40px"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.grid"},
      "ChildOf": {"parent": "view_popup"}}},
    {"name": "snap_item", "components": {
      "Node": {"height": "40px"}, "ChildOf": {"parent": "view_popup"}}},
    {"name": "snap", "components": {
      "Node": {"height": "40px", "width": "100%"}, "Button": {"style": "row"}, "UiAction": {"name": "editor.snap"},
      "ChildOf": {"parent": "snap_item"}}},

    {"name": "play", "components": {
      "Node": {"position_type": "Absolute", "left": "1500px", "top": "0px", "width": "100px", "height": "40px"},
      "Panel": {}, "Button": {"style": "button"}, "UiAction": {"name": "editor.play"}}},
    {"name": "play_tip", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px", "height": "40px"},
      "Panel": {"style": "panel"}, "Tooltip": {"delay_sec": 0}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "play"}}},

    {"name": "tabs", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "200px", "width": "400px", "height": "300px",
               "flex_direction": "Column"},
      "Tabs": {"selected": "hierarchy"}}},
    {"name": "tab_row", "components": {
      "Node": {"height": "40px"}, "ChildOf": {"parent": "tabs"}}},
    {"name": "tab_hierarchy", "components": {
      "Node": {"width": "100px"}, "Panel": {}, "Button": {"style": "button"},
      "TabButton": {"page": "hierarchy"}, "ChildOf": {"parent": "tab_row"}}},
    {"name": "tab_inspector", "components": {
      "Node": {"width": "100px"}, "Panel": {}, "Button": {"style": "button"},
      "TabButton": {"page": "inspector"}, "UiAction": {"name": "editor.tab"},
      "ChildOf": {"parent": "tab_row"}}},
    {"name": "page_hierarchy", "components": {
      "Node": {"flex_grow_factor": 1}, "TabPage": {"name": "hierarchy"},
      "ChildOf": {"parent": "tabs"}}},
    {"name": "page_inspector", "components": {
      "Node": {"flex_grow_factor": 1}, "TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "tabs"}}},

    {"name": "panes", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "600px", "width": "1000px", "height": "200px"}}},
    {"name": "left_pane", "components": {
      "Node": {"width": "300px"}, "ChildOf": {"parent": "panes"}}},
    {"name": "left_splitter", "components": {
      "Node": {"width": "8px"}, "Panel": {}, "Button": {"style": "button"},
      "Splitter": {"target": "left_pane", "min_pixels": 64},
      "ChildOf": {"parent": "panes"}}},
    {"name": "middle_pane", "components": {
      "Node": {"flex_grow_factor": 1}, "ChildOf": {"parent": "panes"}}},
    {"name": "right_splitter", "components": {
      "Node": {"width": "8px"}, "Panel": {}, "Button": {"style": "button"},
      "Splitter": {"target": "right_pane"},
      "ChildOf": {"parent": "panes"}}},
    {"name": "right_pane", "components": {
      "Node": {"width": "200px"}, "ChildOf": {"parent": "panes"}}},

    {"name": "view", "components": {
      "Node": {"position_type": "Absolute", "left": "1200px", "top": "600px", "width": "320px", "height": "180px"},
      "TextureNode": {"texture": "viewport"}, "DropTarget": {"action": "editor.drop"}}},
    {"name": "graph", "components": {
      "Node": {"position_type": "Absolute", "left": "1600px", "top": "600px", "width": "100px", "height": "40px"},
      "DrawingNode": {"drawing": "graph"}}},
    {"name": "asset", "components": {
      "Node": {"position_type": "Absolute", "left": "1200px", "top": "100px", "width": "200px", "height": "40px"},
      "Panel": {}, "Button": {"style": "button"}, "UiAction": {"name": "editor.pick"},
      "DragSource": {"payload": "engine://prefabs/crate.prefab.json"}}}
  ]
}"#;

const ON_SCENE_MENU: Vec2 = Vec2::new(50.0, 20.0);
const ON_VIEW_MENU: Vec2 = Vec2::new(150.0, 20.0);
const ON_SAVE: Vec2 = Vec2::new(100.0, 60.0);
const ON_RECENT: Vec2 = Vec2::new(100.0, 100.0);
const ON_OPEN_A: Vec2 = Vec2::new(300.0, 100.0);
const ON_PLAY: Vec2 = Vec2::new(1550.0, 20.0);
const ON_ASSET: Vec2 = Vec2::new(1250.0, 120.0);
const ON_VIEW: Vec2 = Vec2::new(1300.0, 700.0);
const ON_LEFT_SPLITTER: Vec2 = Vec2::new(304.0, 700.0);
const ON_NOTHING: Vec2 = Vec2::new(1000.0, 500.0);

/// The screen, with a frame after every input.
struct Editor(TestUi);

impl Editor {
    fn new() -> Self {
        Self::with_screen(EDITOR)
    }
    fn with_screen(screen: &str) -> Self {
        let mut test = TestUi::new();
        test.allow_actions(&[
            "editor.save",
            "editor.open_a",
            "editor.grid",
            "editor.snap",
            "editor.play",
            "editor.tab",
            "editor.drop",
            "editor.pick",
        ]);
        test.load(screen);
        test.update();
        Self(test)
    }
    fn input(&mut self, input: UiInput) -> UiInputResult {
        let result = self.0.input(input);
        self.0.update();
        result
    }
    fn point(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(pointer(pixels))
    }
    fn press(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(UiInput {
            pointer_pressed: true,
            pointer_down: true,
            ..pointer(pixels)
        })
    }
    fn drag(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(UiInput {
            pointer_down: true,
            ..pointer(pixels)
        })
    }
    fn release(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(UiInput {
            pointer_released: true,
            ..pointer(pixels)
        })
    }
    fn click(&mut self, pixels: Vec2) -> UiInputResult {
        self.input(UiInput {
            pointer_pressed: true,
            pointer_released: true,
            ..pointer(pixels)
        })
    }
    /// A key while the pointer rests there.
    fn key(&mut self, pixels: Vec2, press: impl FnOnce(&mut UiInput)) -> UiInputResult {
        let mut input = pointer(pixels);
        press(&mut input);
        self.input(input)
    }

    fn is_open(&self, menu: &str) -> bool {
        self.0.of::<MenuRuntime>(menu).open
    }
    fn placed(&self, name: &str) -> &NodeRuntime {
        self.0.of(name)
    }
    fn is_shown(&self, name: &str) -> bool {
        self.placed(name).shown
    }
    fn width(&self, name: &str) -> f32 {
        self.placed(name).size_pixels.x
    }
    fn panel(&self, name: &str) -> &str {
        self.0.of::<Panel>(name).style.text()
    }
    fn disable(&mut self, name: &str) {
        let button = self.0.entity(name);
        self.0.set(button, r#"{"Button": {"disabled": true}}"#);
    }
}

#[test]
fn a_menu_opens_on_a_click_and_its_neighbor_when_it_is_pointed_at() {
    let mut editor = Editor::new();
    assert!(!editor.is_shown("scene_popup"));
    assert_eq!(editor.click(ON_SCENE_MENU).actions, []);
    assert!(editor.is_open("scene_menu") && editor.is_shown("scene_popup"));
    assert_eq!(editor.placed("save").position_pixels, at(0.0, 40.0));
    assert_eq!(editor.panel("scene_menu"), "button_pressed");

    editor.point(ON_VIEW_MENU);
    assert!(!editor.is_open("scene_menu") && editor.is_open("view_menu"));
    assert!(!editor.is_shown("scene_popup") && editor.is_shown("view_popup"));
    assert_eq!(editor.panel("scene_menu"), "button");
    assert_eq!(editor.panel("view_menu"), "button_pressed");
    editor.point(ON_SCENE_MENU);
    assert!(editor.is_open("scene_menu") && !editor.is_open("view_menu"));

    assert_eq!(editor.click(ON_SCENE_MENU).actions, []);
    assert!(!editor.is_open("scene_menu"));
    editor.point(ON_NOTHING);
    assert_eq!(editor.panel("scene_menu"), "button");
    editor.point(ON_VIEW_MENU);
    assert!(!editor.is_open("view_menu"));
}

#[test]
fn a_menu_item_asks_for_its_action_and_closes_the_menu() {
    let mut editor = Editor::new();
    editor.click(ON_SCENE_MENU);
    let saved = editor.click(ON_SAVE);
    assert_eq!(saved.actions, [asked("editor.save")]);
    assert!(!editor.is_open("scene_menu") && !editor.is_shown("scene_popup"));

    editor.click(ON_SCENE_MENU);
    let beside = editor.click(ON_NOTHING);
    assert!(beside.pointer_used);
    assert_eq!(beside.actions, []);
    assert!(!editor.is_open("scene_menu"));

    // The item of a list is a node around its button.
    editor.click(ON_VIEW_MENU);
    let snapped = editor.click(at(150.0, 100.0));
    assert_eq!(snapped.actions, [asked("editor.snap")]);
    assert!(!editor.is_open("view_menu"));
}

#[test]
fn a_menu_item_is_also_picked_in_one_press_drag_and_release() {
    let mut editor = Editor::new();
    editor.press(ON_SCENE_MENU);
    assert!(editor.is_open("scene_menu"));
    editor.drag(ON_SAVE);
    let saved = editor.release(ON_SAVE);
    assert_eq!(saved.actions, [asked("editor.save")]);
    assert!(!editor.is_open("scene_menu"));

    editor.press(ON_SCENE_MENU);
    assert_eq!(editor.release(ON_SCENE_MENU).actions, []);
    assert!(editor.is_open("scene_menu"));
    editor.key(ON_NOTHING, |it| it.focus_lost = true);
    assert!(!editor.is_open("scene_menu"));
}

#[test]
fn a_submenu_opens_when_it_is_pointed_at_and_closes_when_another_item_is() {
    let mut editor = Editor::new();
    editor.click(ON_SCENE_MENU);
    editor.point(ON_RECENT);
    assert!(editor.is_open("scene_menu") && editor.is_open("recent"));
    let open_a = editor.placed("open_a");
    assert_eq!(open_a.position_pixels, at(200.0, 80.0));
    assert!(open_a.stack_index > editor.placed("save").stack_index);

    editor.point(ON_SAVE);
    assert!(editor.is_open("scene_menu") && !editor.is_open("recent"));
    editor.point(ON_RECENT);
    editor.click(ON_RECENT);
    assert!(editor.is_open("scene_menu") && editor.is_open("recent"));
    editor.point(ON_OPEN_A);
    assert!(editor.is_open("recent"));
    let opened = editor.click(ON_OPEN_A);
    assert_eq!(opened.actions, [asked("editor.open_a")]);
    assert!(!editor.is_open("scene_menu") && !editor.is_open("recent"));
}

#[test]
fn cancel_closes_the_innermost_menu_under_a_resting_pointer_too() {
    let mut editor = Editor::new();
    let cancel = |editor: &mut Editor| {
        let cancelled = editor.key(ON_RECENT, |it| it.cancel_pressed = true);
        cancelled.navigation_used
    };
    assert!(!cancel(&mut editor));
    editor.click(ON_SCENE_MENU);
    editor.point(ON_RECENT);
    assert!(editor.is_open("recent"));
    assert!(cancel(&mut editor));
    assert!(editor.is_open("scene_menu") && !editor.is_open("recent"));
    editor.point(ON_RECENT);
    assert!(!editor.is_open("recent"));
    assert!(cancel(&mut editor));
    assert!(!editor.is_open("scene_menu"));
}

#[test]
fn the_arrows_start_at_the_first_item_of_a_menu_and_confirm_runs_it() {
    let mut editor = Editor::new();
    let confirm = |editor: &mut Editor| {
        let confirmed = editor.key(ON_SCENE_MENU, |it| it.confirm_pressed = true);
        confirmed.actions
    };
    editor.click(ON_SCENE_MENU);
    editor.key(ON_SCENE_MENU, |it| {
        it.pressed_direction = Some(UiDirection::Down);
    });
    assert_eq!(confirm(&mut editor), [asked("editor.save")]);
    assert!(!editor.is_open("scene_menu"));
    assert_eq!(confirm(&mut editor), []);
    assert!(!editor.is_open("scene_menu"));
}

#[test]
fn a_tooltip_shows_while_the_pointer_is_on_its_button_and_stays_on_the_display() {
    let mut editor = Editor::new();
    assert!(!editor.is_shown("play_tip"));
    editor.point(ON_PLAY);
    let interaction: &InteractionRuntime = editor.0.of("play");
    assert_eq!(interaction.value, UiInteraction::Hovered);
    assert!(editor.is_shown("play_tip"));
    assert_eq!(editor.placed("play_tip").position_pixels, at(1500.0, 40.0));

    let play = editor.0.entity("play");
    editor.0.set(play, r#"{"Node": {"left": "1820px"}}"#);
    editor.0.update();
    editor.point(at(1870.0, 20.0));
    assert!(editor.is_shown("play_tip"));
    assert_eq!(editor.placed("play_tip").position_pixels, at(1720.0, 40.0));
    editor.point(ON_NOTHING);
    assert!(!editor.is_shown("play_tip"));
}

#[test]
fn a_tooltip_is_as_wide_as_its_text_and_not_as_its_button() {
    let mut editor = Editor::new();
    let tip = editor.0.entity("play_tip");
    let mut show = |max_width: &str| {
        let node = format!(
            r#"{{"Node": {{"width": "auto", "height": "auto", "max_width": "{max_width}"}},
                "Text": {{"key": "A tooltip with many more words than its button has room for", "style": "body"}}}}"#
        );
        editor.0.set(tip, &node);
        editor.point(ON_PLAY);
        editor.placed("play_tip").size_pixels
    };
    let one_line = show("1000px");
    assert!(one_line.x > 200.0 && one_line.x < 1000.0, "{one_line}");
    let wrapped = show("150px");
    assert_eq!(wrapped.x, 150.0);
    assert!(wrapped.y > one_line.y * 1.5, "{wrapped} against {one_line}");
}

#[test]
fn a_tooltip_waits_for_the_pointer_to_rest_also_on_a_disabled_button() {
    let mut editor = Editor::new();
    let tip = editor.0.entity("play_tip");
    editor.0.set(tip, r#"{"Tooltip": {"delay_sec": 0.4}}"#);
    editor.disable("play");
    editor.point(ON_PLAY);
    assert!(!editor.is_shown("play_tip"));
    for _ in 0..30 {
        editor.point(ON_PLAY);
    }
    let interaction: &InteractionRuntime = editor.0.of("play");
    assert_eq!(interaction.value, UiInteraction::None);
    assert!(editor.is_shown("play_tip"));
    editor.point(ON_NOTHING);
    editor.point(ON_PLAY);
    assert!(!editor.is_shown("play_tip"));
}

#[test]
fn tabs_show_the_selected_page_in_the_place_of_the_others() {
    let mut editor = Editor::new();
    let assert_selected = |editor: &Editor, [selected, other]: [&str; 2]| {
        assert!(editor.is_shown(&format!("page_{selected}")));
        assert!(!editor.is_shown(&format!("page_{other}")));
        assert_eq!(editor.panel(&format!("tab_{selected}")), "button_pressed");
        assert_eq!(editor.panel(&format!("tab_{other}")), "button");
    };
    assert_selected(&editor, ["hierarchy", "inspector"]);
    let page = editor.placed("page_hierarchy");
    assert_eq!(page.size_pixels, at(400.0, 260.0));

    let chosen = editor.click(at(150.0, 220.0));
    let expected = UiRequestedAction {
        text: "inspector".into(),
        ..asked("editor.tab")
    };
    assert_eq!(chosen.actions, [expected]);
    let page = editor.placed("page_inspector");
    assert_eq!(page.position_pixels, at(0.0, 240.0));
    editor.point(ON_NOTHING);
    assert_selected(&editor, ["inspector", "hierarchy"]);

    let tabs = editor.0.entity("tabs");
    let tabs: &mut Tabs = editor.0.world().get_mut::<Tabs>(tabs).unwrap();
    tabs.selected = id("hierarchy");
    editor.0.update();
    assert_selected(&editor, ["hierarchy", "inspector"]);
}

#[test]
fn a_dragged_splitter_resizes_its_target_down_to_its_smallest_size() {
    let mut editor = Editor::new();
    assert_eq!(editor.width("left_pane"), 300.0);
    editor.press(ON_LEFT_SPLITTER);
    editor.drag(at(404.0, 700.0));
    assert_eq!(editor.width("left_pane"), 400.0);
    let splitter = editor.placed("left_splitter");
    assert_eq!(splitter.position_pixels.x, 400.0);
    editor.drag(at(0.0, 700.0));
    assert_eq!(editor.width("left_pane"), 64.0);
    assert_eq!(editor.release(at(0.0, 700.0)).actions, []);
    editor.drag(at(300.0, 700.0));
    assert_eq!(editor.width("left_pane"), 64.0);

    // The other way round when the target comes after the splitter.
    assert_eq!(editor.width("right_pane"), 200.0);
    let grip = editor.0.center("right_splitter");
    editor.press(grip);
    editor.drag(grip - at(50.0, 0.0));
    assert_eq!(editor.width("right_pane"), 250.0);
}

#[test]
fn the_pointer_shows_which_way_a_splitter_moves_until_it_is_let_go() {
    use PointerShape::{Arrow, ResizeAcross, ResizeDown};
    let mut editor = Editor::new();
    assert_eq!(editor.point(ON_NOTHING).pointer_shape, Arrow);
    assert_eq!(editor.point(ON_ASSET).pointer_shape, Arrow);
    assert_eq!(editor.point(ON_LEFT_SPLITTER).pointer_shape, ResizeAcross);
    assert_eq!(editor.press(ON_LEFT_SPLITTER).pointer_shape, ResizeAcross);
    // Past its smallest size the splitter stays behind the pointer.
    assert_eq!(editor.drag(ON_NOTHING).pointer_shape, ResizeAcross);
    assert_eq!(editor.release(ON_NOTHING).pointer_shape, Arrow);

    let grip = editor.0.center("left_splitter");
    editor.press(ON_NOTHING);
    assert_eq!(editor.drag(grip).pointer_shape, Arrow);

    let column = replaced(
        EDITOR,
        r#""width": "1000px", "height": "200px"}"#,
        r#""width": "1000px", "height": "200px", "flex_direction": "Column"}"#,
    );
    let column = column.replace(r#"{"width": "8px"}"#, r#"{"height": "8px"}"#);
    let mut stacked = Editor::with_screen(&column);
    let grip = stacked.0.center("left_splitter");
    assert_eq!(stacked.point(grip).pointer_shape, ResizeDown);
}

#[test]
fn a_splitter_leaves_room_for_what_is_on_its_other_side() {
    let mut editor = Editor::new();
    editor.press(ON_LEFT_SPLITTER);
    editor.drag(at(5000.0, 700.0));
    assert!(editor.width("left_pane") > 300.0);
    let left = |name| editor.placed(name).position_pixels.x;
    assert!(left("right_splitter") - left("left_splitter") >= 160.0);
}

#[test]
fn a_texture_node_draws_the_texture_that_the_program_names() {
    let mut editor = Editor::new();
    let draws = |editor: &Editor| editor.0.commands().iter().any(|it| it.texture == 7);
    assert!(!draws(&editor));
    let texture = UiImage {
        texture: 7,
        size_pixels: at(320.0, 180.0),
    };
    editor.0.ui.set_texture(id("viewport"), texture);
    editor.0.update();
    assert!(draws(&editor));

    let view = NodeArea {
        min_pixels: at(1200.0, 600.0),
        size_pixels: at(320.0, 180.0),
    };
    assert_eq!(editor.0.ui.find_node_area("view"), Some(view));
    for not_shown in ["page_inspector", "no_such_node"] {
        assert_eq!(editor.0.ui.find_node_area(not_shown), None);
    }
}

#[test]
fn a_drawing_node_stretches_what_the_program_draws_over_itself() {
    const RED: u32 = 0xff00_00ff;
    let mut editor = Editor::new();
    let red_points = |editor: &Editor| -> Vec<Vec2> {
        let vertices = editor.0.ui.draw_list().vertices.iter();
        let red = vertices.filter(|vertex| vertex.color == RED);
        red.map(|vertex| vertex.position).collect()
    };
    assert_eq!(red_points(&editor), []);
    let points = [at(0.0, 0.0), at(1.0, 0.0), at(2.0, 1.0)];
    let drawing = UiDrawing {
        size_pixels: at(2.0, 1.0),
        vertices: points
            .map(|position| UiVertex {
                position,
                uv: Vec2::ZERO,
                color: RED,
            })
            .to_vec(),
        indices: vec![0, 1, 2],
    };
    editor.0.ui.set_drawing(id("graph"), drawing);
    editor.0.update();
    let stretched = [at(1600.0, 600.0), at(1650.0, 600.0), at(1700.0, 640.0)];
    assert_eq!(red_points(&editor), stretched);
}

#[test]
fn a_drop_asks_for_the_action_of_the_target_with_the_payload() {
    let mut editor = Editor::new();
    editor.press(ON_ASSET);
    editor.drag(ON_VIEW);
    let dropped = UiRequestedAction {
        text: "engine://prefabs/crate.prefab.json".into(),
        ..asked("editor.drop")
    };
    assert_eq!(editor.release(ON_VIEW).actions, [dropped]);

    editor.press(ON_ASSET);
    editor.drag(at(1300.0, 300.0));
    assert_eq!(editor.release(at(1300.0, 300.0)).actions, []);

    // Hardly moved is a click.
    let beside = ON_ASSET + at(1.0, 1.0);
    editor.press(ON_ASSET);
    editor.drag(beside);
    assert_eq!(editor.release(beside).actions, [asked("editor.pick")]);
}

fn asset_center(editor: &Editor) -> Vec2 {
    editor.placed("asset").draw_center_pixels
}

#[test]
fn a_dragged_node_follows_the_pointer_until_it_is_let_go() {
    let mut editor = Editor::new();
    let home = asset_center(&editor);
    editor.press(ON_ASSET);
    editor.drag(ON_VIEW);
    editor.0.update();
    assert_eq!(asset_center(&editor), home + (ON_VIEW - ON_ASSET));
    assert_eq!(editor.release(at(1300.0, 300.0)).actions, []);
    editor.0.update();
    assert_eq!(asset_center(&editor), home);
}

#[test]
fn a_press_that_is_never_let_go_ends_without_a_click_or_a_drop() {
    // As when the window loses the focus: the button is up, but nobody released it.
    let mut editor = Editor::new();
    editor.press(ON_ASSET);
    editor.drag(ON_VIEW);
    assert_eq!(editor.point(ON_VIEW).actions, []);
    assert_eq!(editor.release(ON_VIEW).actions, []);
    editor.press(ON_ASSET);
    assert_eq!(editor.point(ON_ASSET).actions, []);
    assert_eq!(editor.release(ON_ASSET).actions, []);
}

#[test]
fn disabling_a_button_ends_its_drag() {
    let mut editor = Editor::new();
    let home = asset_center(&editor);
    editor.press(ON_ASSET);
    editor.drag(ON_VIEW);
    editor.0.update();
    assert_ne!(asset_center(&editor), home);
    editor.disable("asset");
    editor.drag(at(1310.0, 700.0));
    editor.0.update();
    assert_eq!(asset_center(&editor), home);

    editor.release(at(1310.0, 700.0));
    editor.press(ON_LEFT_SPLITTER);
    editor.drag(at(404.0, 700.0));
    assert_eq!(editor.width("left_pane"), 400.0);
    editor.disable("left_splitter");
    editor.drag(at(450.0, 700.0));
    assert_eq!(editor.width("left_pane"), 400.0);
}

#[test]
fn these_controls_load_only_where_they_belong() {
    let mut test = Editor::new().0;
    let load_error =
        |test: &mut TestUi, old: &str, new: &str| test.load_error(&replaced(EDITOR, old, new));
    for (old, new, reason) in [
        (
            r#""Menu": {}, "ChildOf": {"parent": "bar"}}},
    {"name": "scene_popup""#,
            r#""ChildOf": {"parent": "bar"}}},
    {"name": "scene_popup""#,
            "Popup",
        ),
        (
            r#""ChildOf": {"parent": "play"}"#,
            r#""ChildOf": {"parent": "tab_row"}"#,
            "Tooltip",
        ),
        (
            r#""TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "tabs"}"#,
            r#""TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "panes"}"#,
            "TabPage",
        ),
        (
            r#""target": "left_pane""#,
            r#""target": "view""#,
            "Splitter",
        ),
        (
            r#""target": "left_pane""#,
            r#""target": "nowhere""#,
            "nowhere",
        ),
        (
            r#""action": "editor.drop""#,
            r#""action": "editor.unknown""#,
            "editor.unknown",
        ),
    ] {
        let error = load_error(&mut test, old, new);
        assert!(error.contains(reason), "{new}: {error}");
    }
}

#[derive(Clone, Debug, Reflect)]
struct WatchedItem {
    label: Watched,
}
#[derive(Clone, Debug, Reflect, ViewModel)]
struct HiddenListsViewModel {
    tabs: Vec<WatchedItem>,
    menu: Vec<WatchedItem>,
    undisplayed: Vec<WatchedItem>,
}

const HIDDEN_LISTS: &str = r#"{
  "schema_version": 5,
  "screen": "hidden_lists",
  "entities": [
    {"name": "bar", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "400px", "height": "40px"}}},
    {"name": "scene_menu", "components": {
      "Node": {"width": "100px", "height": "40px"}, "Panel": {}, "Button": {"style": "button"},
      "Menu": {}, "ChildOf": {"parent": "bar"}}},
    {"name": "scene_popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "200px",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"}, "Popup": {}, "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "scene_menu"}}},
    {"name": "menu_list", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "HiddenListsViewModel.menu", "template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"parent": "scene_popup"}}},

    {"name": "tabs", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "200px", "width": "400px", "height": "300px",
               "flex_direction": "Column"},
      "Tabs": {"selected": "hierarchy"}}},
    {"name": "tab_row", "components": {
      "Node": {"height": "40px"}, "ChildOf": {"parent": "tabs"}}},
    {"name": "tab_hierarchy", "components": {
      "Node": {"width": "100px"}, "Panel": {}, "Button": {"style": "button"},
      "TabButton": {"page": "hierarchy"}, "ChildOf": {"parent": "tab_row"}}},
    {"name": "tab_inspector", "components": {
      "Node": {"width": "100px"}, "Panel": {}, "Button": {"style": "button"},
      "TabButton": {"page": "inspector"}, "ChildOf": {"parent": "tab_row"}}},
    {"name": "page_hierarchy", "components": {
      "Node": {"flex_grow_factor": 1}, "TabPage": {"name": "hierarchy"},
      "ChildOf": {"parent": "tabs"}}},
    {"name": "page_inspector", "components": {
      "Node": {"flex_grow_factor": 1, "flex_direction": "Column"}, "TabPage": {"name": "inspector"},
      "ChildOf": {"parent": "tabs"}}},
    {"name": "inspector_list", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "HiddenListsViewModel.tabs", "template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"parent": "page_inspector"}}},

    {"name": "none_box", "components": {
      "Node": {"display": "None", "flex_direction": "Column"}}},
    {"name": "none_list", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "HiddenListsViewModel.undisplayed", "template": "game://ui/widget_row.ui.json"},
      "ChildOf": {"parent": "none_box"}}}
  ]
}"#;
const WIDGET_ROW: &str = r#"{"schema_version": 5, "screen": "widget_row", "entities": [
    {"name": "row", "components": {
      "Node": {"height": "24px"},
      "Text": {"key": "file", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.args.name", "from": "item.label"}]}}}]}"#;

#[test]
fn lists_on_other_pages_in_closed_menus_and_in_hidden_nodes_have_no_rows_and_read_nothing() {
    let items = |labels: &[&str]| -> Vec<WatchedItem> {
        let labels = labels.iter().map(|&label| Watched(label.into()));
        labels.map(|label| WatchedItem { label }).collect()
    };
    let lists = HiddenListsViewModel {
        tabs: items(&["a", "b", "c"]),
        menu: items(&["load", "save"]),
        undisplayed: items(&["hidden"]),
    };
    let mut test =
        TestUi::with_files(&[("game://ui/widget_row.ui.json", WIDGET_ROW)]).with_game(lists);
    test.load(HIDDEN_LISTS);
    test.update();
    let row_counts = |test: &TestUi| {
        ["inspector_list", "menu_list", "none_list"]
            .map(|list| test.of::<UiListRuntime>(list).rows.len())
    };
    let nothing: [&str; 0] = [];
    assert_eq!(row_counts(&test), [0, 0, 0]);
    assert_eq!(read_labels(), nothing);

    let mut click = |pixels: Vec2| {
        test.input(UiInput {
            pointer_pressed: true,
            pointer_released: true,
            ..pointer(pixels)
        });
        read_labels();
        test.update();
        (row_counts(&test), read_labels())
    };
    let (rows, read) = click(at(150.0, 220.0));
    assert_eq!(rows, [3, 0, 0]);
    assert_eq!(read, ["a", "b", "c"]);
    let (rows, read) = click(at(50.0, 220.0));
    assert_eq!(rows, [0, 0, 0]);
    assert_eq!(read, nothing);
    let (rows, read) = click(ON_SCENE_MENU);
    assert_eq!(rows, [0, 2, 0]);
    assert_eq!(read, ["load", "save"]);
    let (rows, read) = click(ON_SCENE_MENU);
    assert_eq!(rows, [0, 0, 0]);
    assert_eq!(read, nothing);
}
