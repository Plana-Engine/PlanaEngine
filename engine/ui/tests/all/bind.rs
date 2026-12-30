//! Values of the game in the nodes that name them, and lists of its arrays.

use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::ui_control::{UiActionInfo, UiActionPart, UiRowPlace};
use plana_ui::components::{
    Button, DragSource, DrawingNode, Node, Panel, Splitter, Text, TextureNode, UiAnimationRuntime,
    UiDisplay, UiListRuntime, UiOpacity, UiTransform,
};
use plana_ui::resources::UiRequestedAction;
use plana_ui::values::UiLength;
use plana_world::components::{ChildOf, Name, Visibility, VisibilityMode};
use plana_world::entity::EntityId;
use plana_world::world::World;
use plana_world::world::params::Res;
use plana_world::{Resource, ViewModel};

use crate::support::{TestUi, asked, at, id, json, replaced};

#[derive(Clone, Debug, Reflect, ViewModel)]
struct HudViewModel {
    prompt: String,
    ammo: u32,
    shown: bool,
    panel_style: String,
    items: Vec<String>,
    aim_offset: Vec2,
}

fn hud(prompt: &str, items: &[&str]) -> HudViewModel {
    HudViewModel {
        prompt: prompt.into(),
        ammo: 12,
        shown: true,
        panel_style: "panel".into(),
        items: names(items),
        aim_offset: Vec2::ZERO,
    }
}
fn names(names: &[&str]) -> Vec<String> {
    names.iter().map(|&name| name.into()).collect()
}

const HUD: &str = r#"{"schema_version": 5, "screen": "hud", "entities": [
    {"name": "root", "components": {"Node": {"width": "100%", "height": "100%", "flex_direction": "Column"}}},
    {"name": "prompt", "components": {
      "Node": {"height": "60px"}, "Panel": {"style": "panel"}, "Text": {"key": "hud.ammo", "style": "body"},
      "Visibility": {"value": "Inherited"},
      "UiBind": {"bindings": [
        {"to": "Text.args.ammo", "from": "HudViewModel.ammo"}, {"to": "Text.key", "from": "HudViewModel.prompt"},
        {"to": "Panel.style", "from": "HudViewModel.panel_style"}, {"to": "Visibility.value", "from": "HudViewModel.shown"}]},
      "ChildOf": {"parent": "root"}}},
    {"name": "inventory", "components": {
      "Node": {"flex_direction": "Column"}, "UiList": {"from": "HudViewModel.items", "template": "game://ui/slot.ui.json"},
      "ChildOf": {"parent": "root"}}}]}"#;

const SLOT_FILE: &str = "game://ui/slot.ui.json";
const SLOT: &str = r#"{"schema_version": 5, "screen": "slot", "entities": [
    {"name": "slot", "components": {"Node": {"height": "40px"}, "Panel": {"style": "button"}}},
    {"name": "label", "components": {
      "Node": {}, "Text": {"key": "empty", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.key", "from": "item"}]}, "ChildOf": {"parent": "slot"}}}]}"#;

fn make_hud(slot: &str) -> TestUi {
    TestUi::with_files(&[(SLOT_FILE, slot)]).with_game(hud("press_e", &[]))
}
fn open_hud(slot: &str) -> TestUi {
    let mut test = make_hud(slot);
    test.load(HUD);
    test.update();
    test
}
fn show_items(test: &mut TestUi, items: &[&str]) {
    test.game_mut::<HudViewModel>().items = names(items);
    test.update();
}
fn rows(test: &TestUi, list: &str) -> Vec<EntityId> {
    let entities = test.ui.world().entities();
    let rows = &test.of::<UiListRuntime>(list).rows;
    rows.iter()
        .map(|row| entities.resolve(&row.entity).unwrap())
        .collect()
}
/// The text keys that the rows of the inventory show.
fn item_keys(test: &TestUi) -> Vec<String> {
    let world = test.ui.world();
    let texts = world.query::<(EntityId, &Text)>();
    let key_in = |row: &EntityId| {
        let mut texts = texts.iter();
        let (_, text) = texts.find(|(text, _)| world.parent_of(*text) == Some(*row))?;
        Some(text.key?.text().to_owned())
    };
    let rows = rows(test, "inventory");
    rows.iter().map(|row| key_in(row).unwrap()).collect()
}

#[test]
fn a_binding_copies_the_values_of_the_game_in_every_frame() {
    let mut test = open_hud(SLOT);
    let ammo = |test: &TestUi| {
        let prompt: &Text = test.of("prompt");
        prompt.args.0.get("ammo").cloned()
    };
    assert_eq!(test.of::<Text>("prompt").key, Some(id("press_e")));
    assert_eq!(ammo(&test), Some(12.into()));
    let prompt = test.entity("prompt");
    assert_eq!(test.text(prompt).string, "press_e");

    let hud = test.game_mut::<HudViewModel>();
    hud.ammo = 3;
    hud.prompt = "reload".into();
    hud.panel_style = "button".into();
    hud.shown = false;
    test.update();
    assert_eq!(ammo(&test), Some(3.into()));
    assert_eq!(test.of::<Text>("prompt").key, Some(id("reload")));
    assert_eq!(test.of::<Panel>("prompt").style, id("button"));
    let visibility = |test: &TestUi| test.of::<Visibility>("prompt").value;
    assert_eq!(visibility(&test), VisibilityMode::Hidden);
    assert!(!test.placed(prompt).shown);

    test.game_mut::<HudViewModel>().shown = true;
    test.update();
    assert_eq!(visibility(&test), VisibilityMode::Inherited);
}

#[test]
fn another_game_world_changes_values_and_rows_together() {
    let mut test = open_hud(SLOT);
    show_items(&mut test, &["sword"]);
    let first = test.game.take();
    test.update();
    let mut test = test.with_game(hud("second", &["shield"]));
    test.update();
    assert_eq!(item_keys(&test), ["shield"]);
    assert_eq!(test.of::<Text>("prompt").key, Some(id("second")));
    test.game = first;
    test.update();
    assert_eq!(item_keys(&test), ["sword"]);
    assert_eq!(test.of::<Text>("prompt").key, Some(id("press_e")));
}

#[test]
fn a_list_keeps_a_copy_of_its_template_for_every_item() {
    let mut test = open_hud(SLOT);
    let entity_count = |test: &TestUi| test.ui.world().entities().all().len();
    let without_items = entity_count(&test);
    assert_eq!(rows(&test, "inventory"), []);

    show_items(&mut test, &["sword", "shield", "potion"]);
    assert_eq!(item_keys(&test), ["sword", "shield", "potion"]);
    assert_eq!(entity_count(&test), without_items + 6);
    assert_eq!(test.of::<UiListRuntime>("inventory").shown_item_count, 3);
    let three = rows(&test, "inventory");
    let top = |row: usize| test.placed(three[row]).position_pixels.y;
    assert_eq!(top(1), top(0) + 40.0);

    show_items(&mut test, &["axe"]);
    assert_eq!(item_keys(&test), ["axe"]);
    assert_eq!(rows(&test, "inventory"), three[..1]);
    assert_eq!(entity_count(&test), without_items + 2);
    show_items(&mut test, &[]);
    assert_eq!(entity_count(&test), without_items);
}

#[test]
fn rows_lie_in_the_order_of_their_items_when_a_new_one_takes_the_place_of_a_gone_entity() {
    let mut test = make_hud(SLOT);
    let banner = r#"{"schema_version": 5, "screen": "banner", "entities": [
        {"name": "banner", "components": {"Node": {"height": "10px"}}},
        {"name": "line", "components": {"Node": {"height": "10px"}, "ChildOf": {"parent": "banner"}}}]}"#;
    for (path, screen) in [
        ("game://ui/banner.ui.json", banner),
        ("game://ui/hud.ui.json", HUD),
    ] {
        let game = test.game.as_ref();
        test.ui.open_screen(path, &json(screen), game).unwrap();
    }
    show_items(&mut test, &["sword"]);
    test.ui.close_screen("game://ui/banner.ui.json").unwrap();
    show_items(&mut test, &["sword", "shield"]);
    assert_eq!(item_keys(&test), ["sword", "shield"]);
    let rows = rows(&test, "inventory");
    let top = |row: usize| test.placed(rows[row]).position_pixels.y;
    assert_eq!(top(1), top(0) + 40.0);
}

#[test]
fn a_control_in_a_row_asks_for_its_action_with_the_item() {
    let slot = r#"{"schema_version": 5, "screen": "slot", "entities": [{"name": "slot", "components": {
        "Node": {"height": "40px", "width": "200px"}, "Panel": {}, "Button": {"style": "button"},
        "UiAction": {"name": "slot.use"}}}]}"#;
    let mut test = make_hud(slot);
    test.allow_actions(&["slot.use"]);
    test.load(HUD);
    show_items(&mut test, &["sword", "shield", "potion"]);
    let row = rows(&test, "inventory")[2];
    let on_row = test.placed(row).position_pixels + at(10.0, 10.0);
    let expected = UiRequestedAction {
        row: Some(UiRowPlace {
            list: Some(id("inventory")),
            item: 2,
        }),
        ..asked("slot.use")
    };
    assert_eq!(test.click(on_row).actions, [expected]);
}

#[derive(Clone, Debug, Reflect)]
struct FieldRow {
    template: String,
    label: String,
}
#[derive(Clone, Debug, Reflect, ViewModel)]
struct FieldRowsViewModel {
    rows: Vec<FieldRow>,
}

const BOOL_ROW: &str = "game://ui/bool_row.ui.json";

fn row_template(name: &str, height: &str) -> String {
    format!(
        r#"{{"schema_version": 5, "screen": "{name}", "entities": [{{"name": "{name}", "components": {{
            "Node": {{"height": "{height}", "width": "200px"}}, "Text": {{"key": "{{label}}", "style": "body"}},
            "UiBind": {{"bindings": [{{"to": "Text.args.label", "from": "item.label"}}]}}}}}}]}}"#
    )
}

#[test]
fn an_item_can_name_another_template_of_its_list() {
    let screen = r#"{"schema_version": 5, "screen": "rows", "entities": [{"name": "rows", "components": {
        "Node": {"width": "400px", "height": "300px", "flex_direction": "Column", "overflow_y": "Scroll"},
        "ScrollPosition": {},
        "UiList": {"from": "FieldRowsViewModel.rows", "template": "game://ui/text_row.ui.json",
                   "item_templates": ["game://ui/bool_row.ui.json"]}}}]}"#;
    let row = |template: &str, label: &str| FieldRow {
        template: template.into(),
        label: label.into(),
    };
    let files = [
        (
            "game://ui/text_row.ui.json",
            &*row_template("text_row", "24px"),
        ),
        (BOOL_ROW, &*row_template("bool_row", "24px")),
    ];
    let mut test = TestUi::with_files(&files).with_game(FieldRowsViewModel {
        rows: vec![row("", "name"), row(BOOL_ROW, "enabled")],
    });
    test.load(screen);
    let row_names = |test: &mut TestUi| {
        test.update();
        let rows = rows(test, "rows").into_iter();
        rows.map(|row| test.get::<Name>(row).name.clone())
            .collect::<Vec<_>>()
    };
    assert_eq!(row_names(&mut test), ["text_row", "bool_row"]);
    test.game_mut::<FieldRowsViewModel>().rows[0].template = BOOL_ROW.into();
    assert_eq!(row_names(&mut test), ["bool_row", "bool_row"]);

    test.files.0.set(BOOL_ROW, row_template("bool_row", "30px"));
    test.load(screen);
    test.update();
    let heights = rows(&test, "rows").into_iter();
    let heights: Vec<_> = heights.map(|row| test.area(row)[3]).collect();
    assert_eq!(heights, [30.0, 30.0]);
}

fn one_node(components: &str) -> String {
    format!(
        r#"{{"schema_version": 5, "screen": "one", "entities": [
            {{"name": "one", "components": {{"Node": {{}}, {components}}}}}]}}"#
    )
}

#[test]
fn a_binding_must_fit_the_game_and_its_node() {
    let mut test = make_hud(SLOT);
    let bound_text = |to: &str, from: &str| {
        format!(
            r#""Text": {{"key": "a", "style": "body"}}, "UiBind": {{"bindings": [{{"to": "{to}", "from": "{from}"}}]}}"#
        )
    };
    let list = |from: &str, template: &str| {
        format!(r#""UiList": {{"from": "{from}", "template": "game://ui/{template}.ui.json"}}"#)
    };
    let shown = r#""Visibility": {"value": "Inherited"},
        "UiBind": {"bindings": [{"to": "Visibility.value", "from": "HudViewModel.prompt"}]}"#;
    let styled =
        r#""UiBind": {"bindings": [{"to": "Panel.style", "from": "HudViewModel.panel_style"}]}"#;
    for (components, reason) in [
        (bound_text("Text.key", "score.value"), "score.value"),
        (
            bound_text("Text.key", "HudViewModel.score"),
            "HudViewModel.score",
        ),
        (
            bound_text("Text.key", "HudViewModel.ammo"),
            "HudViewModel.ammo",
        ),
        (
            bound_text("Text.args.aim", "HudViewModel.aim_offset"),
            "HudViewModel.aim_offset",
        ),
        (shown.into(), "HudViewModel.prompt"),
        (styled.into(), "Panel"),
        (bound_text("Text.key", "item"), "item"),
        (list("HudViewModel.ammo", "slot"), "HudViewModel.ammo"),
        (list("HudViewModel.items", "missing"), "missing.ui.json"),
        (list("item", "slot"), "item"),
    ] {
        let error = test.load_error(&one_node(&components));
        assert!(error.contains(reason), "{components}: {error}");
    }

    test.game = None;
    let error = test.load_error(HUD);
    assert!(error.contains("no game runs"), "{error}");
}

#[test]
fn the_template_of_a_list_is_checked_with_the_screen() {
    let mut test = make_hud(SLOT);
    let one = |components: &str| {
        format!(
            r#"{{"schema_version": 5, "screen": "slot", "entities": [
                {{"name": "a", "components": {{"Node": {{}} {components}}}}}]}}"#
        )
    };
    let two_roots = replaced(SLOT, r#", "ChildOf": {"parent": "slot"}"#, "");
    let no_parent = replaced(SLOT, r#"{"parent": "slot"}"#, r#"{"parent": "missing"}"#);
    let unnamed = replaced(SLOT, r#""name": "label", "#, "");
    for (slot, reason) in [
        (two_roots, "root"),
        (replaced(SLOT, r#""item""#, r#""item.name""#), "item.name"),
        (one(r#", "Panel": {"style": "missing"}"#), "missing"),
        (
            one(
                r#", "UiList": {"from": "HudViewModel.items", "template": "game://ui/slot.ui.json"}"#,
            ),
            "UiList",
        ),
        (unnamed, "needs a name"),
        (no_parent, "missing"),
        (r#"{"schema_version": 5,"#.into(), "slot.ui.json"),
    ] {
        test.files.0.set(SLOT_FILE, slot.clone());
        let error = test.load_error(HUD);
        assert!(error.contains(reason), "{slot}: {error}");
    }
}

#[derive(Clone, Debug, Reflect)]
struct TypedRow {
    title: String,
    done: bool,
}
#[derive(Clone, Debug, Reflect, ViewModel)]
struct TypedRowsViewModel {
    rows: Vec<TypedRow>,
}

#[test]
fn a_binding_in_a_row_names_a_field_of_the_item_with_a_fitting_type() {
    let row = TypedRow {
        title: "a".into(),
        done: false,
    };
    let screen = one_node(
        r#""UiList": {"from": "TypedRowsViewModel.rows", "template": "game://ui/slot.ui.json"}"#,
    );
    let slot = |field: &str| replaced(SLOT, r#""item""#, &format!(r#""item.{field}""#));
    let mut test = TestUi::with_files(&[(SLOT_FILE, &slot("title"))])
        .with_game(TypedRowsViewModel { rows: vec![row] });
    test.load(&screen);
    for wrong in ["Titel", "Done"] {
        test.files.0.set(SLOT_FILE, slot(wrong));
        let error = test.load_error(&screen);
        assert!(error.contains(&format!("item.{wrong}")), "{error}");
    }
}

#[test]
fn a_template_opened_alone_shows_its_preview_item() {
    let mut test = make_hud(SLOT);
    let error = test.load_error(SLOT);
    assert!(error.contains("preview_item"), "{error}");
    let previewed = |item: &str| {
        let mut slot = json(SLOT);
        slot.set("preview_item", json(item));
        slot
    };
    test.load_json(&previewed(r#""sword""#));
    test.update();
    assert_eq!(test.of::<Text>("label").key, Some(id("sword")));
    for wrong in ["3", "[1, 2]"] {
        let error = test.load_error(&previewed(wrong).to_compact_text());
        assert!(error.contains("item"), "{error}");
    }

    // The list of a game shows the items of the game.
    let slot = previewed(r#""sword""#).to_compact_text();
    test.files.0.set(SLOT_FILE, slot);
    test.load(HUD);
    show_items(&mut test, &["potion"]);
    assert_eq!(item_keys(&test), ["potion"]);

    test.load(
        r#"{"schema_version": 5, "screen": "bag", "preview_item": {"things": ["sword", "shield"]}, "entities": [
            {"name": "bag", "components": {"Node": {}}},
            {"name": "inventory", "components": {"Node": {}, "ChildOf": {"parent": "bag"},
                "UiList": {"from": "item.things", "template": "game://ui/slot.ui.json"}}}]}"#,
    );
    test.update();
    assert_eq!(item_keys(&test), ["sword", "shield"]);
}

#[derive(Clone, Debug, Reflect, ViewModel)]
struct MeterViewModel {
    fill: String,
    left: String,
    top: String,
    payload: String,
    disabled: bool,
}

#[test]
fn bindings_set_the_place_and_size_of_nodes_and_what_controls_hold() {
    const CRATE: &str = "game://prefabs/crate.prefab.json";
    let mut test = TestUi::new().with_game(MeterViewModel {
        fill: "25%".into(),
        left: "50%".into(),
        top: "6px".into(),
        payload: CRATE.into(),
        disabled: true,
    });
    test.load(
        r#"{"schema_version": 5, "screen": "meter", "entities": [
        {"name": "track", "components": {"Node": {"width": "400px", "height": "40px"}}},
        {"name": "fill", "components": {
          "ChildOf": {"parent": "track"}, "Node": {"width": "0px", "height": "0px"},
          "UiBind": {"bindings": [{"to": "Node.width", "from": "MeterViewModel.fill"},
            {"to": "Node.height", "from": "MeterViewModel.top"}]}}},
        {"name": "tile", "components": {
          "ChildOf": {"parent": "track"},
          "Node": {"position_type": "Absolute", "width": "20px", "height": "20px"}, "Button": {"style": "button"},
          "DragSource": {"payload": ""}, "TextureNode": {"texture": ""}, "DrawingNode": {"drawing": ""},
          "UiBind": {"bindings": [{"to": "Node.left", "from": "MeterViewModel.left"}, {"to": "Node.top", "from": "MeterViewModel.top"},
            {"to": "DragSource.payload", "from": "MeterViewModel.payload"},
            {"to": "TextureNode.texture", "from": "MeterViewModel.payload"},
            {"to": "DrawingNode.drawing", "from": "MeterViewModel.payload"},
            {"to": "Button.disabled", "from": "MeterViewModel.disabled"}]}}}]}"#,
    );
    test.update();
    let size = |test: &TestUi| {
        let fill: &Node = test.of("fill");
        (fill.width, fill.height)
    };
    let bound = (UiLength::Percent(25.0), UiLength::Px(6.0));
    assert_eq!(size(&test), bound);
    assert_eq!(test.area(test.entity("fill")), [0.0, 0.0, 100.0, 6.0]);
    assert_eq!(test.area(test.entity("tile")), [200.0, 6.0, 20.0, 20.0]);
    assert_eq!(test.of::<DragSource>("tile").payload, CRATE);
    assert_eq!(test.of::<TextureNode>("tile").texture, id(CRATE));
    assert_eq!(test.of::<DrawingNode>("tile").drawing, id(CRATE));
    assert!(test.of::<Button>("tile").disabled);

    test.game_mut::<MeterViewModel>().fill = "not a length".into();
    test.update();
    assert_eq!(size(&test), bound);
}

#[derive(Clone, Debug, Reflect, ViewModel)]
struct DrawerViewModel {
    open: bool,
}

#[test]
fn a_binding_takes_a_node_out_of_the_layout_and_puts_it_back() {
    let mut test = TestUi::new().with_game(DrawerViewModel { open: false });
    test.load(
        r#"{"schema_version": 5, "screen": "drawer", "entities": [
        {"name": "column", "components": {
          "Node": {"width": "400px", "height": "300px", "flex_direction": "Column"}}},
        {"name": "view", "components": {"ChildOf": {"parent": "column"}, "Node": {"flex_grow_factor": 1}}},
        {"name": "drawer", "components": {
          "ChildOf": {"parent": "column"}, "Node": {"height": "100px", "flex_shrink_factor": 0},
          "UiBind": {"bindings": [{"to": "Node.display", "from": "DrawerViewModel.open"}]}}}]}"#,
    );
    let height = |test: &TestUi, name: &str| test.area(test.entity(name))[3];
    test.update();
    assert_eq!(test.of::<Node>("drawer").display, UiDisplay::None);
    assert_eq!(test.ui.find_node_area("drawer"), None);
    assert_eq!(height(&test, "view"), 300.0);

    test.game_mut::<DrawerViewModel>().open = true;
    test.update();
    assert_eq!(test.of::<Node>("drawer").display, UiDisplay::Flex);
    assert_eq!(height(&test, "drawer"), 100.0);
    assert_eq!(height(&test, "view"), 200.0);
}

#[derive(Clone, Debug, Reflect, ViewModel)]
struct NeedleViewModel {
    offset: Vec2,
    scale: Vec2,
    angle_deg: f32,
    opacity: f32,
    hits: u32,
}

#[test]
fn bindings_move_and_fade_a_node_and_play_its_clip_again() {
    let mut test = TestUi::new().with_game(NeedleViewModel {
        offset: at(12.0, -4.0),
        scale: at(2.0, 0.5),
        angle_deg: 30.0,
        opacity: 0.25,
        hits: 0,
    });
    test.load(
        r#"{"schema_version": 5, "screen": "needle", "entities": [
        {"name": "needle", "components": {
          "Node": {}, "UiTransform": {}, "UiOpacity": {},
          "UiBind": {"bindings": [{"to": "UiTransform.translation_pixels", "from": "NeedleViewModel.offset"},
            {"to": "UiTransform.scale", "from": "NeedleViewModel.scale"},
            {"to": "UiTransform.rotation", "from": "NeedleViewModel.angle_deg"},
            {"to": "UiOpacity.value", "from": "NeedleViewModel.opacity"}]}}},
        {"name": "stamp", "components": {
          "Node": {}, "UiAnimation": {"keys": [{"time_sec": 0, "opacity": 0}, {"time_sec": 1}]},
          "UiBind": {"bindings": [{"to": "UiAnimation.replay_trigger", "from": "NeedleViewModel.hits"}]}}},
        {"name": "bump", "components": {
          "Node": {},
          "UiAnimation": {"autoplay": false, "keys": [{"time_sec": 0, "opacity": 0}, {"time_sec": 1}]},
          "UiBind": {"bindings": [{"to": "UiAnimation.replay_trigger", "from": "NeedleViewModel.hits"}]}}}]}"#,
    );
    let opacities_after = |test: &mut TestUi, delta_sec: f64| {
        test.update_after(delta_sec);
        ["stamp", "bump"].map(|name| {
            let animation: &UiAnimationRuntime = test.of(name);
            animation.run.unwrap().pose.opacity
        })
    };
    assert_eq!(opacities_after(&mut test, 0.0), [0.0, 1.0]);
    let transform: &UiTransform = test.of("needle");
    assert_eq!(transform.translation_pixels, at(12.0, -4.0));
    assert_eq!(transform.scale, at(2.0, 0.5));
    assert_eq!(transform.rotation.0, 30.0);
    assert_eq!(test.of::<UiOpacity>("needle").value, 0.25);

    assert_eq!(opacities_after(&mut test, 2.0), [1.0, 1.0]);
    test.game_mut::<NeedleViewModel>().hits = 1;
    assert_eq!(opacities_after(&mut test, 0.5), [0.0, 0.0]);
    assert_eq!(opacities_after(&mut test, 0.5), [0.5, 0.5]);
}

#[test]
fn a_splitter_in_a_row_resizes_a_node_of_its_own_row() {
    let slot = r#"{"schema_version": 5, "screen": "slot", "entities": [
        {"name": "row", "components": {"Node": {"height": "40px"}}},
        {"name": "left", "components": {"Node": {"width": "120px"}, "ChildOf": {"parent": "row"}}},
        {"name": "divider", "components": {
          "Node": {"width": "8px"}, "Button": {"style": "button"}, "Splitter": {"target": "left"},
          "ChildOf": {"parent": "row"}}}]}"#;
    let mut test = open_hud(slot);
    show_items(&mut test, &["a", "b"]);
    let world = test.ui.world();
    let splitters = world.query::<(&Splitter, &ChildOf)>();
    let mut target_rows: Vec<_> = splitters
        .iter()
        .map(|(splitter, row)| {
            let target = world.entities().resolve(&splitter.target).unwrap();
            assert_eq!(test.get::<Name>(target).name, "left");
            let row = world.entities().resolve(&row.parent).unwrap();
            assert_eq!(world.parent_of(target), Some(row));
            row
        })
        .collect();
    target_rows.sort_unstable();
    target_rows.dedup();
    assert_eq!(target_rows.len(), 2);
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Gun {
    ammo: u32,
}
#[derive(Clone, Debug, Reflect, ViewModel)]
struct GunViewModel {
    ammo_text: String,
}
fn gun_view_model(gun: Res<Gun>) -> GunViewModel {
    GunViewModel {
        ammo_text: format!("{} left", gun.ammo),
    }
}

#[test]
fn a_screen_shows_a_view_model_that_is_made_from_the_game_each_frame() {
    let mut game = World::new(0);
    game.register_game_resource::<Gun>();
    game.register_view_model(gun_view_model);
    game.set_resource(Gun { ammo: 12 });
    let mut test = TestUi::new();
    test.game = Some(game);
    let screen = r#"{"schema_version": 5, "screen": "hud", "entities": [
        {"name": "ammo", "components": {"Node": {}, "Text": {"style": "body"},
            "UiBind": {"bindings": [{"from": "GunViewModel.ammo_text", "to": "Text.key"}]}}}]}"#;
    test.load(screen);
    let shown = |test: &mut TestUi| {
        test.update();
        test.of::<Text>("ammo").key.unwrap().text()
    };
    assert_eq!(shown(&mut test), "12 left");
    let game = test.game.as_mut().unwrap();
    game.resource_mut::<Gun>().unwrap().ammo = 3;
    assert_eq!(shown(&mut test), "3 left");

    let error = test.load_error(&screen.replace("ammo_text", "amo_text"));
    assert!(
        error.contains("unknown field 'amo_text' (known: ammo_text)"),
        "{error}"
    );
    let error = test.load_error(&screen.replace("GunViewModel.ammo_text", "Gun.ammo"));
    assert!(error.contains("'Gun' is a resource"), "{error}");
}

#[test]
fn a_screen_asks_for_an_action_only_with_a_control_that_gives_what_it_takes() {
    let mut test = TestUi::new();
    let action = |name: &str, takes| UiActionInfo {
        name: id(name),
        takes: Some(takes),
        code: "",
    };
    test.ui.set_actions([
        action("sound.set_volume", &[UiActionPart::Slider][..]),
        action("bag.select_item", &[UiActionPart::Row][..]),
        action(
            "bag.search",
            &[UiActionPart::Text, UiActionPart::TextEdit][..],
        ),
        action("bag.drop", &[UiActionPart::TextEdit][..]),
    ]);
    let with = |name: &str| {
        format!(
            r#"{{"schema_version": 5, "screen": "sound", "entities": [{{"name": "a", "components": {{
            "Node": {{}}, "Button": {{"style": "button"}}, "UiAction": {{"name": "{name}"}}}}}}]}}"#
        )
    };
    let error = test.load_error(&with("sound.set_volume"));
    assert!(
        error.contains("takes a Slider, which 'a' does not give"),
        "{error}"
    );
    let error = test.load_error(&with("bag.select_item"));
    assert!(error.contains("takes a Row"), "{error}");

    let with_target = r#"{"schema_version": 5, "screen": "bag", "entities": [{"name": "a", "components": {
        "Node": {}, "DropTarget": {"action": "bag.drop"}}}]}"#;
    let error = test.load_error(with_target);
    assert!(error.contains("takes a TextEdit"), "{error}");
    let with_video = r#"{"schema_version": 5, "screen": "bag", "entities": [{"name": "a", "components": {
        "Node": {}, "Slider": {"style": "slider"}, "VideoNode": {"video": "game://a.mp4", "finished_action": "sound.set_volume"}}}]}"#;
    let error = test.load_error(with_video);
    assert!(error.contains("takes a Slider"), "{error}");
    let menu = r#"{"schema_version": 5, "screen": "bag", "input_mode": "menu",
        "cancel_action": "bag.select_item", "entities": []}"#;
    let error = test.load_error(menu);
    assert!(error.contains("which Escape does not give"), "{error}");
}
