use plana_core::json::Json;
use plana_core::json_object;
use plana_gameplay::player::Player;
use plana_platform::input::{InputFrame, KeyCode};
use plana_world::components::{Visibility, VisibilityMode};
use plana_world::entity::EntityId;

use crate::yard::{FIRST_LAMP, LAMP, POST, SECOND_LAMP, Yard, entity, place, scene};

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

#[test]
fn a_click_picks_the_entity_that_took_the_place_of_a_deleted_one() {
    let mut yard = Yard::new();
    let old = yard.find(POST);
    let world = &mut yard.commands.runtime_mut().world;
    world.despawn(old);
    let new = world.spawn("Post");
    assert_eq!(new.index, old.index);
    yard.step(1);
    let rows = yard.count_entities() - 2;
    let picked = (0..rows as u32).any(|row| {
        yard.click_at(yard.outliner_row(row), &[]);
        yard.editor.borrow().selection().active() == Some(new)
    });
    assert!(picked);
}

#[test]
fn a_right_click_on_a_row_picks_it_and_opens_its_menu() {
    let mut yard = Yard::new();
    let row = yard.outliner_row(1);
    for down in [true, false] {
        let mut frame = InputFrame {
            pointer_position: Some(row),
            ..InputFrame::default()
        };
        frame.keys.down.set(KeyCode::MouseRight, down);
        frame.keys.record(KeyCode::MouseRight, down);
        yard.commands.runtime_mut().platform().inject_input(frame);
        yard.step(1);
    }
    assert_eq!(yard.selected(), [FIRST_LAMP]);
    assert!(yard.shows("selected_menu_popup"));
}

#[test]
fn what_the_game_made_is_listed_only_while_it_plays() {
    let mut yard = Yard::new();
    let player = {
        let players = yard.world().query::<(EntityId, &Player)>();
        let (player, _) = players.into_iter().next().expect("the level has a player");
        player
    };
    let can_pick = |yard: &mut Yard| {
        (0..5).any(|row| {
            yard.click_at(yard.outliner_row(row), &[]);
            yard.editor.borrow().selection().active() == Some(player)
        })
    };
    assert!(!can_pick(&mut yard));
    yard.commands.runtime_mut().set_paused(false);
    yard.step(3);
    yard.commands.runtime_mut().set_paused(true);
    yard.step(1);
    assert!(can_pick(&mut yard));
}

#[test]
fn an_open_prefab_is_listed_without_its_preview_stage() {
    let mut yard = Yard::new();
    yard.open(LAMP);
    let name_of_row = |yard: &mut Yard, row| {
        yard.click_at(yard.outliner_row(row), &[]);
        let editor = yard.editor.borrow();
        let active = editor.selection().active().expect("a row is picked");
        yard.world().name_of(active).to_owned()
    };
    // The root starts open, so its part is listed under it.
    assert_eq!(name_of_row(&mut yard, 0), "Lamp");
    assert_eq!(name_of_row(&mut yard, 1), "Bulb");
    // Nothing is in the third row to pick.
    assert_eq!(name_of_row(&mut yard, 2), "Bulb");
}
