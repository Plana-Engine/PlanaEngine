use plana_agent::EditSource;
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::reflect::FieldFilter;
use plana_editor::fields::{parse_number, show_number, split_unit};
use plana_editor::names::{matches_search, space_words};
use plana_world::components::{
    Exposure, PointLight, RectLight, Transform, Visibility, VisibilityMode,
};

use crate::yard::{FIRST_LAMP, LAMP, POST, SECOND_LAMP, YARD, Yard, entity, place, scene};

const FIRST: &str = "018f3a10-0000-4000-8000-0000000000b1";
const SECOND: &str = "018f3a10-0000-4000-8000-0000000000b2";
const THIRD: &str = "018f3a10-0000-4000-8000-0000000000b3";

/// The entity named `probe`, selected.
fn probe(components: Json) -> Yard {
    let mut yard = Yard::with_scene(&scene(vec![entity(FIRST, "probe", components)]));
    yard.select(&[FIRST]);
    yard
}

fn labels(yard: &Yard) -> Vec<String> {
    let rows = yard.details().rows.into_iter();
    rows.map(|row| row.label).collect()
}

#[test]
fn numbers_show_short_and_units_stand_apart() {
    assert_eq!(show_number(&Json::from(100_000.0)), "100000");
    assert_eq!(show_number(&Json::from(200_000.0_f32)), "200000");
    assert_eq!(show_number(&Json::from(0.05_f32)), "0.05");
    assert_eq!(parse_number("half"), None);
    let shown = |name| {
        let (name, unit) = split_unit(name);
        format!("{name}|{unit}")
    };
    assert_eq!(shown("base_height_m"), "Base Height|m");
    assert_eq!(shown("density_per_m"), "Density|1/m");
    assert_eq!(shown("turn_speed_deg_per_sec"), "Turn Speed|°/s");
    assert_eq!(shown("shutter_fraction"), "Shutter Fraction|");
    assert_eq!(shown("Deg"), "Deg|");
    assert_eq!(shown("per_sec"), "Per|s");
}

#[test]
fn names_read_as_words_and_a_search_takes_its_words_in_any_order() {
    assert_eq!(space_words("sky_yaw_deg"), "Sky Yaw Deg");
    assert_eq!(space_words("UIScale"), "UI Scale");
    assert_eq!(space_words("ev100"), "Ev100");
    assert_eq!(space_words(""), "");
    assert!(matches_search("View: Lighting Only", "lighting view"));
    assert!(matches_search("Rigid Body", "rigid body"));
    assert!(!matches_search("Rigid Body", "rigid box"));
    assert!(matches_search("Rigid Body", ""));
}

#[test]
fn nothing_selected_says_so() {
    let yard = Yard::new();
    let details = yard.details();
    assert_eq!(details.title, "Nothing selected");
    assert!(!details.can_add);
    assert_eq!(details.rows, []);
}

#[test]
fn an_enum_is_chosen_from_its_list_and_a_closed_component_hides_its_rows() {
    let mut yard = probe(json_object! { "Visibility": Json::object() });
    let open = yard.in_row("Value", 0.8);
    // The options open under the field, 22 pixels each, inside a border and a padding.
    let option = |place: f32| open + Vec2::new(0.0, 10.0 + 3.0 + 22.0 * place + 11.0);
    yard.click_at(open, &[]);
    yard.click_at(option(1.0), &[]);
    let visibility = |yard: &Yard| {
        yard.world()
            .get::<Visibility>(yard.find(FIRST))
            .unwrap()
            .value
    };
    assert_eq!(visibility(&yard), VisibilityMode::Visible);

    yard.click_at(yard.in_row("Visibility", 0.2), &[]);
    assert!(!labels(&yard).contains(&"Value".to_owned()));
    yard.click_at(open, &[]);
    yard.click_at(option(2.0), &[]);
    assert_eq!(visibility(&yard), VisibilityMode::Visible);
}

#[test]
fn an_edit_goes_to_every_selected_entity_as_one_undo_step() {
    let at = |x: f64| json_object! { "Transform": place(x, x, x) };
    let mut yard = Yard::with_scene(&scene(vec![
        entity(FIRST, "edit_a", at(1.0)),
        entity(SECOND, "edit_b", at(2.0)),
    ]));
    yard.select(&[SECOND, FIRST]);
    let position = |yard: &Yard, uuid| {
        let transform = yard.world().get::<Transform>(yard.find(uuid)).unwrap();
        let at = transform.position;
        [at.x, at.y, at.z]
    };
    let steps = |yard: &Yard| yard.commands.undo_stack().steps().len();
    let before = steps(&yard);
    yard.retype(yard.in_row("Position", 0.55), "7");
    assert_eq!(position(&yard, FIRST), [7.0, 1.0, 1.0]);
    assert_eq!(position(&yard, SECOND), [7.0, 2.0, 2.0]);
    assert_eq!(steps(&yard), before + 1);

    // A click that selects nothing still gives the value being typed to both.
    yard.click_at(yard.in_row("Position", 0.75), &[]);
    yard.type_text("5");
    yard.click("deselect");
    yard.step(1);
    assert_eq!(position(&yard, FIRST), [7.0, 5.0, 1.0]);
    assert_eq!(position(&yard, SECOND), [7.0, 5.0, 2.0]);
    assert_eq!(yard.selected(), [""; 0]);

    yard.undo();
    assert_eq!(position(&yard, SECOND), [7.0, 2.0, 2.0]);
    yard.undo();
    assert_eq!(position(&yard, SECOND), [2.0; 3]);
    assert_eq!(position(&yard, FIRST), [1.0; 3]);
}

#[test]
fn a_field_says_why_it_does_not_take_what_was_typed() {
    let mut yard =
        probe(json_object! { "Transform": Json::object(), "PointLight": Json::object() });
    yard.search_details("intensity");
    let label = labels(&yard)[1].clone();
    let intensity = |yard: &Yard| {
        let light = yard.world().get::<PointLight>(yard.find(FIRST)).unwrap();
        light.intensity_lm
    };
    let before = intensity(&yard);
    yard.retype(yard.in_row(&label, 0.8), "bright");
    assert!(yard.status().contains("number"), "{}", yard.status());
    yard.retype(yard.in_row(&label, 0.8), "-7");
    assert!(yard.status().contains('0'), "{}", yard.status());
    assert!((intensity(&yard) - before).abs() < 1e-6);
    yard.retype(yard.in_row(&label, 0.8), "250");
    assert!((intensity(&yard) - 250.0).abs() < 1e-6);
    assert!(yard.row(&label).can_reset);
}

#[test]
fn up_and_down_change_a_number_by_one_step() {
    let mut yard = probe(json_object! { "Transform": Json::object() });
    yard.click_at(yard.in_row("Position", 0.55), &[]);
    let mut press = |key, wanted: f64| {
        let platform = yard.commands.runtime_mut().platform();
        platform.inject_text_edit_key(key, false);
        yard.step(2);
        let x = yard.x_of(FIRST);
        assert!((x - wanted).abs() < 1e-9, "{x}, not {wanted}");
    };
    press(KeyCode::Up, 0.1);
    press(KeyCode::Up, 0.2);
    press(KeyCode::Down, 0.1);
    yard.type_text("5");
    let platform = yard.commands.runtime_mut().platform();
    platform.inject_text_edit_key(KeyCode::Home, false);
    platform.inject_text_edit_key(KeyCode::Up, false);
    yard.step(2);
    let stepped = yard.x_of(FIRST);
    // Leaving the field keeps the step.
    yard.click("details_search");
    yard.step(1);
    assert_eq!(yard.x_of(FIRST), stepped);
    assert_eq!(yard.row("Position").x, stepped.to_string());
}

#[test]
fn typed_angles_stay_as_typed_while_the_rotation_is_still_theirs() {
    let mut yard = probe(json_object! { "Transform": Json::object() });
    yard.search_details("rotation");
    let label = labels(&yard)[1].clone();
    yard.retype(yard.in_row(&label, 0.55), "100");
    let row = yard.row(&label);
    assert_eq!([&*row.x, &*row.y, &*row.z], ["100", "0", "0"]);

    let turned = json_object! {
        "rotation": Json::Array(vec![10.0.into(), 20.0.into(), 30.0.into()]),
    };
    let components = json_object! { "Transform": turned };
    yard.run(
        "entity_patch",
        json_object! { "uuid": FIRST, "components": components },
    );
    yard.step(1);
    let row = yard.row(&label);
    assert_eq!([&*row.x, &*row.y, &*row.z], ["10", "20", "30"]);
}

#[test]
fn an_optional_field_is_set_on_every_selected_entity_and_edited_only_while_set() {
    let grading = json_object! { "color_grading.saturation": 0.5 };
    let volume = |fields| json_object! { "Transform": Json::object(), "PostProcessVolume": fields };
    let mut yard = Yard::with_scene(&scene(vec![
        entity(FIRST, "volume_a", volume(Json::object())),
        entity(SECOND, "volume_b", volume(grading)),
    ]));
    yard.select(&[FIRST, SECOND]);
    yard.search_details("saturation");
    let label = labels(&yard)[2].clone();
    let saturation = |yard: &Yard, uuid| {
        let pool = yard.world().pool_by_name("PostProcessVolume").unwrap();
        let volume = pool.read_json(yard.find(uuid), FieldFilter::Saved);
        volume.unwrap()["color_grading.saturation"].as_f64()
    };
    yard.select(&[FIRST]);
    let tick = yard.in_row(&label, 0.0) + Vec2::new(33.0, 0.0);
    let slider = yard.in_row(&label, 0.5);
    yard.click_at(slider, &[]);
    assert_eq!(saturation(&yard, FIRST), None);

    yard.select(&[SECOND, FIRST]);
    yard.click_at(tick, &[]);
    assert_eq!(saturation(&yard, FIRST), Some(1.0));
    assert_eq!(saturation(&yard, SECOND), Some(0.5));
    yard.select(&[FIRST]);
    yard.click_at(slider, &[]);
    assert!(saturation(&yard, FIRST).is_some_and(|value| (value - 1.0).abs() > 1e-6));
    yard.select(&[SECOND, FIRST]);
    yard.click_at(tick, &[]);
    assert_eq!(saturation(&yard, FIRST), None);
    assert_eq!(saturation(&yard, SECOND), None);
}

#[test]
fn a_slider_drag_is_one_undo_step_and_keeps_agents_off_the_entity() {
    let mut yard = probe(json_object! {
        "Transform": Json::object(), "Camera": Json::object(), "Exposure": Json::object(),
    });
    yard.search_details("ev100");
    let ev100 = |yard: &Yard| {
        yard.world()
            .get::<Exposure>(yard.find(FIRST))
            .unwrap()
            .ev100
    };
    let start = ev100(&yard);
    let [from, to] = [0.5, 0.6].map(|part| yard.in_row("Ev100", part));
    let agent = EditSource::Agent("test".to_owned());
    let rename = json_object! { "uuid": FIRST, "name": "taken" };
    let steps = yard.commands.undo_stack().steps().len();

    yard.point(from, true, true, &[]);
    let pressed = ev100(&yard);
    yard.point(to, true, false, &[]);
    let dragged = ev100(&yard);
    assert!((pressed - start).abs() > 1e-6);
    assert!(dragged > pressed);
    yard.commands
        .invoke("entity_patch", &rename, &agent)
        .expect_err("the entity is being dragged");
    yard.point(to, false, true, &[]);
    assert_eq!(yard.commands.undo_stack().steps().len(), steps + 1);

    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    assert!((ev100(&yard) - start).abs() < 1e-6);
    yard.press(KeyCode::KeyY, &[KeyCode::LeftControl]);
    assert!((ev100(&yard) - dragged).abs() < 1e-6);
    yard.commands
        .invoke("entity_patch", &rename, &agent)
        .expect("nobody holds the entity");
}

#[test]
fn dragging_the_bar_before_a_number_changes_it_from_where_the_drag_began() {
    let mut yard = probe(json_object! { "Transform": place(1.0, 0.0, -5.0) });
    // The narrow bar of X stands before its field.
    let bar = yard.in_row("Position", 0.44) + Vec2::new(6.0, 0.0);
    yard.point(bar, true, true, &[]);
    assert!((yard.x_of(FIRST) - 1.0).abs() < 1e-6);
    yard.point(bar + Vec2::new(40.0, 0.0), true, false, &[]);
    let there = yard.x_of(FIRST);
    assert!(there > 1.0, "{there}");
    yard.point(bar + Vec2::new(-40.0, 0.0), true, false, &[]);
    assert!(yard.x_of(FIRST) < 1.0);
    yard.point(bar + Vec2::new(40.0, 0.0), false, true, &[]);
    yard.undo();
    assert!((yard.x_of(FIRST) - 1.0).abs() < 1e-6);
}

#[test]
fn only_the_fields_that_a_save_keeps_have_rows() {
    let mut yard = probe(json_object! {
        "Transform": Json::object(), "DirectionalLight": Json::object(),
    });
    let mut finds = |search: &str| {
        yard.search_details(search);
        assert_eq!(yard.details().search, search);
        !yard.details().rows.is_empty()
    };
    assert!(finds("Position"));
    assert!(!finds("TeleportSerial"));
    assert!(!finds("GlobalTransform"));
    // By a field's or a component's name, with or without the spaces.
    assert!(finds("illuminance_lux"));
    assert!(finds("Illuminance Lux"));
    assert!(finds("DirectionalLight"));
    assert!(finds("Directional Light"));
}

#[test]
fn components_are_added_and_removed_and_undo_takes_it_back() {
    let mut yard = probe(json_object! { "Transform": Json::object() });
    let is_lit = |yard: &Yard| yard.world().has::<PointLight>(yard.find(FIRST));
    yard.click("add_component");
    yard.type_text("pointlight");
    let choices = yard.node("dialog_choices").min_pixels;
    yard.click_at(choices + Vec2::new(40.0, 12.0), &[]);
    if yard.shows("dialog_box") {
        yard.click("dialog_confirm");
    }
    assert!(is_lit(&yard));
    assert!(!yard.shows("dialog_box"));

    let right_end = yard.in_row("Point Light", 1.0);
    yard.click_at(right_end - Vec2::new(26.0, 0.0), &[]);
    assert!(!is_lit(&yard));
    yard.undo();
    assert!(is_lit(&yard));
    yard.undo();
    assert!(!is_lit(&yard));
}

#[test]
fn add_component_brings_what_the_component_needs() {
    let mut yard = probe(json_object! { "Transform": Json::object() });
    let has = |yard: &Yard, name| {
        let pool = yard.world().pool_by_name(name).unwrap();
        pool.contains(yard.find(FIRST))
    };
    yard.click("add_component");
    yard.type_text("Behavior");
    yard.submit();
    assert!(has(&yard, "Behavior"));
    assert!(has(&yard, "AiController"));
    assert!(yard.status().contains("AiController"));
    yard.undo();
    assert!(!has(&yard, "Behavior"));
    assert!(!has(&yard, "AiController"));
}

#[test]
fn a_field_of_an_instance_goes_back_to_the_value_of_its_prefab() {
    let mut yard = Yard::new();
    let parts = yard.world().with_descendants(&[yard.find(FIRST_LAMP)]);
    let bulb = parts[1];
    let bulb = yard.world().entities().uuid(bulb).unwrap().to_string();
    yard.select(&[&bulb]);
    assert!(!yard.row("Position").can_reset);
    yard.retype(yard.in_row("Position", 0.55), "3");
    let row = yard.row("Position");
    assert_eq!(row.label, "Position *");
    assert!(row.can_reset);
    assert_eq!(row.x, "3");
    let label_end = yard.in_row("Position", 0.44);
    yard.click_at(label_end - Vec2::new(12.0, 0.0), &[]);
    let row = yard.row("Position");
    assert_eq!([&*row.x, &*row.y, &*row.z], ["0", "1", "0"]);

    yard.select(&[POST]);
    assert!(!yard.row("Position").can_reset);
}

#[test]
fn a_reset_gives_each_selected_entity_the_value_of_its_own_prefab() {
    const TALL_LAMP: &str = "game://prefabs/tall_lamp.prefab.json";
    let bulb = json_object! {
        "Transform": place(0.0, 5.0, 0.0),
        "ChildOf": json_object! { "parent": FIRST },
    };
    let root = json_object! { "Transform": Json::object() };
    let tall = scene(vec![
        entity(FIRST, "Tall Lamp", root),
        entity(SECOND, "Bulb", bulb),
    ]);
    let instance = |uuid, x, prefab: &str| {
        let components = json_object! {
            "Transform": place(x, 0.0, 0.0),
            "Prefab": json_object! { "path": prefab },
        };
        entity(uuid, "Lamp", components)
    };
    let lamps = scene(vec![
        instance(FIRST_LAMP, 2.0, LAMP),
        instance(SECOND_LAMP, 4.0, TALL_LAMP),
    ]);
    let mut yard = Yard::with_files(&[(YARD, &lamps), (TALL_LAMP, &tall)], |_| {});
    let bulbs = [FIRST_LAMP, SECOND_LAMP].map(|lamp| {
        let parts = yard.world().with_descendants(&[yard.find(lamp)]);
        yard.world().entities().uuid(parts[1]).unwrap().to_string()
    });
    yard.select(&[&bulbs[0], &bulbs[1]]);
    let read_y = |yard: &Yard| {
        let place = |bulb: &String| yard.world().get::<Transform>(yard.find(bulb)).unwrap();
        bulbs.each_ref().map(|bulb| place(bulb).position.y)
    };
    yard.retype(yard.in_row("Position", 0.55), "3");
    assert_eq!(read_y(&yard), [1.0, 5.0]);
    let label_end = yard.in_row("Position", 0.44);
    yard.click_at(label_end - Vec2::new(12.0, 0.0), &[]);
    assert!(!yard.row("Position").can_reset);
    assert_eq!(read_y(&yard), [1.0, 5.0]);
}

#[test]
fn a_change_that_is_not_saved_yet_is_marked_with_who_made_it() {
    let mut yard = Yard::new();
    let components = json_object! { "Transform": place(3.0, 0.0, 0.0) };
    let patch = json_object! { "uuid": POST, "components": components };
    let agent = EditSource::Agent("test".to_owned());
    yard.commands
        .invoke("entity_patch", &patch, &agent)
        .unwrap();
    yard.select(&[POST]);
    assert_eq!(yard.details().title, "Post *");
    assert_eq!(yard.row("Position").label, "Position * AI");
    yard.retype(yard.in_row("Position", 0.55), "4");
    assert_eq!(yard.row("Position").label, "Position *");
}

#[test]
fn a_link_is_picked_from_a_list_and_shows_the_name_of_its_target() {
    let light = || json_object! { "Transform": Json::object(), "RectLight": Json::object() };
    let mut yard = Yard::with_scene(&scene(vec![
        entity(FIRST, "left", light()),
        entity(SECOND, "right", light()),
        entity(
            THIRD,
            "the_target",
            json_object! { "Transform": Json::object() },
        ),
    ]));
    let target = |yard: &Yard, uuid| {
        let light = yard.world().get::<RectLight>(yard.find(uuid)).unwrap();
        light
            .source_mesh
            .is_some()
            .then(|| light.source_mesh.unwrap().id.to_string())
    };
    yard.select(&[FIRST, SECOND]);
    yard.search_details("source mesh");
    assert_eq!(yard.row("Source Mesh").value_style.text(), "editor_muted");
    yard.click_at(yard.in_row("Source Mesh", 0.7), &[]);
    yard.type_text("the_target");
    yard.click("dialog_confirm");
    yard.step(1);
    assert_eq!(target(&yard, FIRST).as_deref(), Some(THIRD));
    assert_eq!(target(&yard, SECOND).as_deref(), Some(THIRD));
    let row = yard.details().rows.swap_remove(1);
    assert_eq!(row.value, "the_target");

    yard.run("entity_despawn", json_object! { "uuid": THIRD });
    yard.step(1);
    let row = yard.details().rows.swap_remove(1);
    assert_eq!(row.value_style.text(), "editor_error");
    yard.undo();
    yard.undo();
    assert_eq!(target(&yard, FIRST), None);
    assert_eq!(target(&yard, SECOND), None);
}

#[test]
fn details_say_why_an_entity_does_not_look_as_its_values_say() {
    let mesh = |path: &str, layer: &str| {
        json_object! {
            "Transform": Json::object(),
            "Mesh": json_object! { "mesh_asset_path": path },
            "Collider": json_object! { "layer": layer },
        }
    };
    let spot = json_object! { "inner_cone_deg": 40.0, "outer_cone_deg": 30.0 };
    let sun = || json_object! { "DirectionalLight": Json::object(), "Transform": Json::object() };
    let mut yard = Yard::with_scene(&scene(vec![
        entity(FIRST, "sun_one", sun()),
        entity(SECOND, "sun_two", sun()),
        entity(
            THIRD,
            "crate",
            mesh("game://models/not_there.glb", "NoSuchLayer"),
        ),
        entity(POST, "plain", mesh("engine://primitives/box", "default")),
        entity(
            FIRST_LAMP,
            "spot",
            json_object! { "Transform": Json::object(), "SpotLight": spot },
        ),
        entity(
            SECOND_LAMP,
            "lens",
            json_object! {
                "Transform": Json::object(),
                "Camera": Json::object(),
                "Projection": json_object! { "near_plane_m": 5.0, "far_plane_m": 2.0 },
            },
        ),
    ]));
    let mut note_of = |uuid| {
        yard.select(&[uuid]);
        yard.details().note
    };
    assert_eq!(note_of(FIRST), "");
    assert!(note_of(SECOND).contains("sun_one"));
    let crate_note = note_of(THIRD);
    assert!(crate_note.contains("Mesh.mesh_asset_path"), "{crate_note}");
    assert!(crate_note.contains("NoSuchLayer"), "{crate_note}");
    assert_eq!(note_of(POST), "");
    assert_ne!(note_of(FIRST_LAMP), "");
    assert_ne!(note_of(SECOND_LAMP), "");
}
