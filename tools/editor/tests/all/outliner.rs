use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::input::KeyCode;
use plana_world::components::{Visibility, VisibilityMode};

use crate::yard::{FIRST_LAMP, POST, SECOND_LAMP, Yard, entity, place, scene};

const FIRST: &str = "018f3a10-0000-4000-8000-0000000000a1";
const SECOND: &str = "018f3a10-0000-4000-8000-0000000000a2";
const THIRD: &str = "018f3a10-0000-4000-8000-0000000000a3";
const FOURTH: &str = "018f3a10-0000-4000-8000-0000000000a4";
const FIFTH: &str = "018f3a10-0000-4000-8000-0000000000a5";

/// group_a over lamp_a, and group_b over lamp_b and wall_b.
fn make_groups() -> Yard {
    let root = || json_object! { "Transform": Json::object() };
    let under = |parent: &str| {
        json_object! { "Transform": Json::object(), "ChildOf": json_object! { "Parent": parent } }
    };
    Yard::with_scene(&scene(vec![
        entity(FIRST, "group_a", root()),
        entity(SECOND, "lamp_a", under(FIRST)),
        entity(THIRD, "group_b", root()),
        entity(FOURTH, "lamp_b", under(THIRD)),
        entity(FIFTH, "wall_b", under(THIRD)),
    ]))
}

#[test]
fn a_range_in_a_filtered_list_takes_only_the_matching_rows() {
    let mut yard = make_groups();
    yard.click("outliner_search");
    yard.type_text("lamp");
    // The rows are group_a, lamp_a, group_b, lamp_b: the groups only show where the lamps are.
    yard.click_at(yard.outliner_row(1), &[]);
    assert_eq!(yard.selected(), [SECOND]);
    yard.click_at(yard.outliner_row(3), &[KeyCode::LeftShift]);
    assert_eq!(yard.selected(), [SECOND, FOURTH]);
}

#[test]
fn a_range_grows_and_shrinks_from_the_first_picked_row() {
    let mut yard = Yard::new();
    let shift = [KeyCode::LeftShift];
    yard.click_at(yard.outliner_row(0), &[]);
    yard.click_at(yard.outliner_row(2), &shift);
    assert_eq!(yard.selected(), [POST, FIRST_LAMP, SECOND_LAMP]);
    yard.click_at(yard.outliner_row(1), &shift);
    assert_eq!(yard.selected(), [POST, FIRST_LAMP]);
    yard.click_at(yard.outliner_row(0), &[KeyCode::LeftControl]);
    assert_eq!(yard.selected(), [FIRST_LAMP]);
}

#[test]
fn entities_are_found_by_component_and_enter_picks_the_first() {
    let mut yard = Yard::new();
    yard.click("outliner_search");
    yard.type_text("mesh");
    yard.submit();
    assert_eq!(yard.selected(), [FIRST_LAMP]);
}

#[test]
fn a_row_dropped_on_another_goes_under_it_and_stays_in_place() {
    let transform = |x, y, z| json_object! { "Transform": place(x, y, z) };
    let mut yard = Yard::with_scene(&scene(vec![
        entity(FIRST, "shelf", transform(10.0, 0.0, 0.0)),
        entity(SECOND, "cup", transform(1.0, 2.0, 3.0)),
    ]));
    yard.drag(yard.outliner_row(1), yard.outliner_row(0));
    assert_eq!(yard.parent_of(SECOND).as_deref(), Some(FIRST));
    assert!((yard.x_of(SECOND) + 9.0).abs() < 1e-6);

    // A parent cannot go under its own child.
    yard.drag(yard.outliner_row(0), yard.outliner_row(1));
    assert_eq!(yard.parent_of(FIRST), None);

    // Dropped below the last row, it is on its own again.
    yard.drag(yard.outliner_row(1), yard.outliner_row(5));
    assert_eq!(yard.parent_of(SECOND), None);
    assert!((yard.x_of(SECOND) - 1.0).abs() < 1e-6);
    yard.undo();
    assert_eq!(yard.parent_of(SECOND).as_deref(), Some(FIRST));
    yard.undo();
    assert_eq!(yard.parent_of(SECOND), None);
}

#[test]
fn the_arrow_keys_walk_the_rows_and_ctrl_a_selects_all() {
    let mut yard = make_groups();
    yard.click_at(yard.outliner_row(0), &[]);
    yard.press(KeyCode::Right, &[]);
    yard.press(KeyCode::Right, &[]);
    assert_eq!(yard.selected(), [SECOND]);
    yard.press(KeyCode::Down, &[]);
    assert_eq!(yard.selected(), [THIRD]);
    yard.press(KeyCode::Home, &[]);
    assert_eq!(yard.selected(), [FIRST]);
    yard.press(KeyCode::Left, &[]);
    yard.press(KeyCode::End, &[KeyCode::LeftShift]);
    assert_eq!(yard.selected(), [FIRST, THIRD]);
    yard.press(KeyCode::KeyA, &[KeyCode::LeftControl]);
    assert_eq!(yard.selected(), [FIRST, THIRD]);
}

#[test]
fn the_eye_hides_an_entity_and_brings_its_own_value_back() {
    let mut yard = Yard::new();
    let value_of = |yard: &Yard| {
        let visibility = yard.world().get::<Visibility>(yard.find(POST));
        visibility.map(|visibility| visibility.value)
    };
    yard.run(
        "entity_patch",
        json_object! {
            "Uuid": POST,
            "Components": json_object! { "Visibility": json_object! { "Value": "Visible" } },
        },
    );
    yard.select(&[POST]);
    yard.press(KeyCode::KeyH, &[]);
    assert_eq!(value_of(&yard), Some(VisibilityMode::Hidden));
    yard.press(KeyCode::KeyH, &[]);
    assert_eq!(value_of(&yard), Some(VisibilityMode::Visible));
}
