//! Values of the game in the nodes that name them, and lists of its arrays.

use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::ui_control::UiRowPlace;
use plana_ui::components::{
    Button, DragSource, DrawingNode, Node, Panel, Splitter, Text, TextureNode, UiAnimationRuntime,
    UiDisplay, UiListRuntime, UiOpacity, UiTransform,
};
use plana_ui::resources::UiRequestedAction;
use plana_ui::values::UiLength;
use plana_world::Resource;
use plana_world::components::{ChildOf, Name, Visibility, VisibilityMode};
use plana_world::entity::EntityId;

use crate::support::{TestUi, asked, at, id, json, replaced};

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Hud {
    prompt: String,
    ammo: u32,
    shown: bool,
    panel_style: String,
    items: Vec<String>,
    aim_offset: Vec2,
}

fn hud(prompt: &str, items: &[&str]) -> Hud {
    Hud {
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

const HUD: &str = r#"{"SchemaVersion": 5, "Screen": "hud", "Entities": [
    {"Name": "root", "Components": {"Node": {"Width": "100%", "Height": "100%", "FlexDirection": "Column"}}},
    {"Name": "prompt", "Components": {
      "Node": {"Height": "60px"}, "Panel": {"Style": "panel"}, "Text": {"Key": "hud.ammo", "Style": "body"},
      "Visibility": {"Value": "Inherited"},
      "UiBind": {"Bindings": [
        {"To": "Text.Args.ammo", "From": "Hud.Ammo"}, {"To": "Text.Key", "From": "Hud.Prompt"},
        {"To": "Panel.Style", "From": "Hud.PanelStyle"}, {"To": "Visibility.Value", "From": "Hud.Shown"}]},
      "ChildOf": {"Parent": "root"}}},
    {"Name": "inventory", "Components": {
      "Node": {"FlexDirection": "Column"}, "UiList": {"From": "Hud.Items", "Template": "game://ui/slot.ui.json"},
      "ChildOf": {"Parent": "root"}}}]}"#;

const SLOT_FILE: &str = "game://ui/slot.ui.json";
const SLOT: &str = r#"{"SchemaVersion": 5, "Screen": "slot", "Entities": [
    {"Name": "slot", "Components": {"Node": {"Height": "40px"}, "Panel": {"Style": "button"}}},
    {"Name": "label", "Components": {
      "Node": {}, "Text": {"Key": "empty", "Style": "body"},
      "UiBind": {"Bindings": [{"To": "Text.Key", "From": "item"}]}, "ChildOf": {"Parent": "slot"}}}]}"#;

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
    test.game_mut::<Hud>().items = names(items);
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

    let hud = test.game_mut::<Hud>();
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

    test.game_mut::<Hud>().shown = true;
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
    let banner = r#"{"SchemaVersion": 5, "Screen": "banner", "Entities": [
        {"Name": "banner", "Components": {"Node": {"Height": "10px"}}},
        {"Name": "line", "Components": {"Node": {"Height": "10px"}, "ChildOf": {"Parent": "banner"}}}]}"#;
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
    let slot = r#"{"SchemaVersion": 5, "Screen": "slot", "Entities": [{"Name": "slot", "Components": {
        "Node": {"Height": "40px", "Width": "200px"}, "Panel": {}, "Button": {"Style": "button"},
        "UiAction": {"Name": "slot.use"}}}]}"#;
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
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct FieldRows {
    rows: Vec<FieldRow>,
}

const BOOL_ROW: &str = "game://ui/bool_row.ui.json";

fn row_template(name: &str, height: &str) -> String {
    format!(
        r#"{{"SchemaVersion": 5, "Screen": "{name}", "Entities": [{{"Name": "{name}", "Components": {{
            "Node": {{"Height": "{height}", "Width": "200px"}}, "Text": {{"Key": "{{label}}", "Style": "body"}},
            "UiBind": {{"Bindings": [{{"To": "Text.Args.label", "From": "item.Label"}}]}}}}}}]}}"#
    )
}

#[test]
fn an_item_can_name_another_template_of_its_list() {
    let screen = r#"{"SchemaVersion": 5, "Screen": "rows", "Entities": [{"Name": "rows", "Components": {
        "Node": {"Width": "400px", "Height": "300px", "FlexDirection": "Column", "OverflowY": "Scroll"},
        "ScrollPosition": {},
        "UiList": {"From": "FieldRows.Rows", "Template": "game://ui/text_row.ui.json",
                   "ItemTemplates": ["game://ui/bool_row.ui.json"], "Virtual": true}}}]}"#;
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
    let mut test = TestUi::with_files(&files).with_game(FieldRows {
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
    test.game_mut::<FieldRows>().rows[0].template = BOOL_ROW.into();
    assert_eq!(row_names(&mut test), ["bool_row", "bool_row"]);

    test.files.0.set(BOOL_ROW, row_template("bool_row", "30px"));
    let error = test.load_error(screen);
    assert!(error.contains("height"), "{error}");
}

fn one_node(components: &str) -> String {
    format!(
        r#"{{"SchemaVersion": 5, "Screen": "one", "Entities": [
            {{"Name": "one", "Components": {{"Node": {{}}, {components}}}}}]}}"#
    )
}

#[test]
fn a_binding_must_fit_the_game_and_its_node() {
    let mut test = make_hud(SLOT);
    let bound_text = |to: &str, from: &str| {
        format!(
            r#""Text": {{"Key": "a", "Style": "body"}}, "UiBind": {{"Bindings": [{{"To": "{to}", "From": "{from}"}}]}}"#
        )
    };
    let list = |from: &str, template: &str| {
        format!(r#""UiList": {{"From": "{from}", "Template": "game://ui/{template}.ui.json"}}"#)
    };
    let shown = r#""Visibility": {"Value": "Inherited"},
        "UiBind": {"Bindings": [{"To": "Visibility.Value", "From": "Hud.Prompt"}]}"#;
    let styled = r#""UiBind": {"Bindings": [{"To": "Panel.Style", "From": "Hud.PanelStyle"}]}"#;
    for (components, reason) in [
        (bound_text("Text.Key", "Score.Value"), "Score.Value"),
        (bound_text("Text.Key", "Hud.Score"), "Hud.Score"),
        (bound_text("Text.Key", "Hud.Ammo"), "Hud.Ammo"),
        (
            bound_text("Text.Args.aim", "Hud.AimOffset"),
            "Hud.AimOffset",
        ),
        (shown.into(), "Hud.Prompt"),
        (styled.into(), "Panel"),
        (bound_text("Text.Key", "item"), "item"),
        (list("Hud.Ammo", "slot"), "Hud.Ammo"),
        (list("Hud.Items", "missing"), "missing.ui.json"),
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
            r#"{{"SchemaVersion": 5, "Screen": "slot", "Entities": [
                {{"Name": "a", "Components": {{"Node": {{}} {components}}}}}]}}"#
        )
    };
    let two_roots = replaced(SLOT, r#", "ChildOf": {"Parent": "slot"}"#, "");
    let no_parent = replaced(SLOT, r#"{"Parent": "slot"}"#, r#"{"Parent": "missing"}"#);
    let unnamed = replaced(SLOT, r#""Name": "label", "#, "");
    for (slot, reason) in [
        (two_roots, "root"),
        (replaced(SLOT, r#""item""#, r#""item.Name""#), "item.Name"),
        (one(r#", "Panel": {"Style": "missing"}"#), "missing"),
        (
            one(r#", "UiList": {"From": "Hud.Items", "Template": "game://ui/slot.ui.json"}"#),
            "UiList",
        ),
        (unnamed, "needs a name"),
        (no_parent, "missing"),
        (r#"{"SchemaVersion": 5,"#.into(), "slot.ui.json"),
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
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct TypedRows {
    rows: Vec<TypedRow>,
}

#[test]
fn a_binding_in_a_row_names_a_field_of_the_item_with_a_fitting_type() {
    let row = TypedRow {
        title: "a".into(),
        done: false,
    };
    let screen =
        one_node(r#""UiList": {"From": "TypedRows.Rows", "Template": "game://ui/slot.ui.json"}"#);
    let slot = |field: &str| replaced(SLOT, r#""item""#, &format!(r#""item.{field}""#));
    let mut test =
        TestUi::with_files(&[(SLOT_FILE, &slot("Title"))]).with_game(TypedRows { rows: vec![row] });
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
    assert!(error.contains("item"), "{error}");
    let previewed = |item: &str| {
        let mut slot = json(SLOT);
        slot.set("PreviewItem", json(item));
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
        r#"{"SchemaVersion": 5, "Screen": "bag", "PreviewItem": {"Things": ["sword", "shield"]}, "Entities": [
            {"Name": "bag", "Components": {"Node": {}}},
            {"Name": "inventory", "Components": {"Node": {}, "ChildOf": {"Parent": "bag"},
                "UiList": {"From": "item.Things", "Template": "game://ui/slot.ui.json"}}}]}"#,
    );
    test.update();
    assert_eq!(item_keys(&test), ["sword", "shield"]);
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Meter {
    fill: String,
    left: String,
    top: String,
    payload: String,
    disabled: bool,
}

#[test]
fn bindings_set_the_place_and_size_of_nodes_and_what_controls_hold() {
    const CRATE: &str = "game://prefabs/crate.prefab.json";
    let mut test = TestUi::new().with_game(Meter {
        fill: "25%".into(),
        left: "50%".into(),
        top: "6px".into(),
        payload: CRATE.into(),
        disabled: true,
    });
    test.load(
        r#"{"SchemaVersion": 5, "Screen": "meter", "Entities": [
        {"Name": "track", "Components": {"Node": {"Width": "400px", "Height": "40px"}}},
        {"Name": "fill", "Components": {
          "ChildOf": {"Parent": "track"}, "Node": {"Width": "0px", "Height": "0px"},
          "UiBind": {"Bindings": [{"To": "Node.Width", "From": "Meter.Fill"},
            {"To": "Node.Height", "From": "Meter.Top"}]}}},
        {"Name": "tile", "Components": {
          "ChildOf": {"Parent": "track"},
          "Node": {"PositionType": "Absolute", "Width": "20px", "Height": "20px"}, "Button": {"Style": "button"},
          "DragSource": {"Payload": ""}, "TextureNode": {"Texture": ""}, "DrawingNode": {"Drawing": ""},
          "UiBind": {"Bindings": [{"To": "Node.Left", "From": "Meter.Left"}, {"To": "Node.Top", "From": "Meter.Top"},
            {"To": "DragSource.Payload", "From": "Meter.Payload"},
            {"To": "TextureNode.Texture", "From": "Meter.Payload"},
            {"To": "DrawingNode.Drawing", "From": "Meter.Payload"},
            {"To": "Button.Disabled", "From": "Meter.Disabled"}]}}}]}"#,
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

    test.game_mut::<Meter>().fill = "not a length".into();
    test.update();
    assert_eq!(size(&test), bound);
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Drawer {
    open: bool,
}

#[test]
fn a_binding_takes_a_node_out_of_the_layout_and_puts_it_back() {
    let mut test = TestUi::new().with_game(Drawer { open: false });
    test.load(
        r#"{"SchemaVersion": 5, "Screen": "drawer", "Entities": [
        {"Name": "column", "Components": {
          "Node": {"Width": "400px", "Height": "300px", "FlexDirection": "Column"}}},
        {"Name": "view", "Components": {"ChildOf": {"Parent": "column"}, "Node": {"FlexGrowFactor": 1}}},
        {"Name": "drawer", "Components": {
          "ChildOf": {"Parent": "column"}, "Node": {"Height": "100px", "FlexShrinkFactor": 0},
          "UiBind": {"Bindings": [{"To": "Node.Display", "From": "Drawer.Open"}]}}}]}"#,
    );
    let height = |test: &TestUi, name: &str| test.area(test.entity(name))[3];
    test.update();
    assert_eq!(test.of::<Node>("drawer").display, UiDisplay::None);
    assert_eq!(test.ui.find_node_area("drawer"), None);
    assert_eq!(height(&test, "view"), 300.0);

    test.game_mut::<Drawer>().open = true;
    test.update();
    assert_eq!(test.of::<Node>("drawer").display, UiDisplay::Flex);
    assert_eq!(height(&test, "drawer"), 100.0);
    assert_eq!(height(&test, "view"), 200.0);
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Needle {
    offset: Vec2,
    scale: Vec2,
    angle_deg: f32,
    opacity: f32,
    hits: u32,
}

#[test]
fn bindings_move_and_fade_a_node_and_play_its_clip_again() {
    let mut test = TestUi::new().with_game(Needle {
        offset: at(12.0, -4.0),
        scale: at(2.0, 0.5),
        angle_deg: 30.0,
        opacity: 0.25,
        hits: 0,
    });
    test.load(
        r#"{"SchemaVersion": 5, "Screen": "needle", "Entities": [
        {"Name": "needle", "Components": {
          "Node": {}, "UiTransform": {}, "UiOpacity": {},
          "UiBind": {"Bindings": [{"To": "UiTransform.TranslationPixels", "From": "Needle.Offset"},
            {"To": "UiTransform.Scale", "From": "Needle.Scale"},
            {"To": "UiTransform.Rotation", "From": "Needle.AngleDeg"},
            {"To": "UiOpacity.Value", "From": "Needle.Opacity"}]}}},
        {"Name": "stamp", "Components": {
          "Node": {}, "UiAnimation": {"Keys": [{"TimeSec": 0, "Opacity": 0}, {"TimeSec": 1}]},
          "UiBind": {"Bindings": [{"To": "UiAnimation.ReplayTrigger", "From": "Needle.Hits"}]}}},
        {"Name": "bump", "Components": {
          "Node": {},
          "UiAnimation": {"Autoplay": false, "Keys": [{"TimeSec": 0, "Opacity": 0}, {"TimeSec": 1}]},
          "UiBind": {"Bindings": [{"To": "UiAnimation.ReplayTrigger", "From": "Needle.Hits"}]}}}]}"#,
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
    test.game_mut::<Needle>().hits = 1;
    assert_eq!(opacities_after(&mut test, 0.5), [0.0, 0.0]);
    assert_eq!(opacities_after(&mut test, 0.5), [0.5, 0.5]);
}

#[test]
fn a_splitter_in_a_row_resizes_a_node_of_its_own_row() {
    let slot = r#"{"SchemaVersion": 5, "Screen": "slot", "Entities": [
        {"Name": "row", "Components": {"Node": {"Height": "40px"}}},
        {"Name": "left", "Components": {"Node": {"Width": "120px"}, "ChildOf": {"Parent": "row"}}},
        {"Name": "divider", "Components": {
          "Node": {"Width": "8px"}, "Button": {"Style": "button"}, "Splitter": {"Target": "left"},
          "ChildOf": {"Parent": "row"}}}]}"#;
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
