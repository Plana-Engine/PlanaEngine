use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_playtest::Playtest;
use plana_world::components::Transform;
use showcase::Showcase;
use showcase::interaction_showcase::keys::KeyPickup;
use showcase::interaction_showcase::keys_view_model::KeyRingViewModel;
use showcase::interaction_showcase::memos_view_model::MemoViewModel;
use showcase::play::goals::Goals;
use showcase::play::goals_view_model::GoalsViewModel;
use showcase::play::interaction_prompt_view_model::InteractionPromptViewModel;

use crate::on_foot::OnFoot;

const AT_DESK: (f64, f64) = (-2.4, -1.2);
const MEMO: WorldPosition = WorldPosition::new(-3.35, 0.79, -1.35);
const DRAWER: WorldPosition = WorldPosition::new(-3.16, 0.67, -0.85);
const KEY: WorldPosition = WorldPosition::new(-3.1, 0.76, -0.85);
const AT_RED_DOOR: (f64, f64) = (2.0, -2.4);
const RED_DOOR: WorldPosition = WorldPosition::new(2.0, 1.1, -3.5);
const AT_STORE: (f64, f64) = (-2.0, -2.4);
const STORE_DOOR: WorldPosition = WorldPosition::new(-2.0, 1.1, -3.5);

fn take_key(play: &mut OnFoot) {
    play.use_from(AT_DESK, "Drawer", DRAWER);
    let pickups = play
        .world
        .query::<(plana_world::entity::EntityId, &KeyPickup)>();
    let (key, _) = pickups.first().expect("the open drawer shows its key");
    play.look_at(KEY);
    play.ticks(1);
    assert_eq!(play.focused(), Some(key));
    play.tap_interact();
    play.ticks(1);
    assert!(!play.world.entities().is_alive(key));
    assert_eq!(play.keys(), ["red_key"]);
}

#[test]
fn the_red_door_stays_locked_until_the_player_brings_its_key() {
    let mut play = OnFoot::start("interaction");
    play.aim(AT_RED_DOOR, "RedDoor", RED_DOOR);
    assert_eq!(play.offered().prompt, "prompt.open_door");
    play.tap_interact();
    assert!(!play.door("RedDoor").open);
    assert_eq!(play.heard(), ["game://audio/door_locked.wav"]);
    play.ticks(60);

    take_key(&mut play);
    play.aim(AT_RED_DOOR, "RedDoor", RED_DOOR);
    assert_eq!(play.offered().prompt, "prompt.unlock_door");
    play.tap_interact();
    play.ticks(1);
    let door = play.door("RedDoor");
    assert!(door.open && door.unlocked);
    let reached = &play.shown::<Goals>().reached;
    assert!(reached.contains(&StringId::new("unlock_door")));
}

#[test]
fn an_opened_door_swings_and_stays_open_when_the_game_is_swapped() {
    let mut play = OnFoot::start("interaction");
    let door = play.named("StoreDoor");
    let closed = play.get::<Transform>(door).rotation;
    play.use_from(AT_STORE, "StoreDoor", STORE_DOOR);
    assert!(play.door("StoreDoor").open);
    let open = play.get::<Transform>(door).rotation;
    assert!(open.dot(closed).abs() < 0.9);

    let tick = play.tick();
    let dropped = play.swap_game(Some(Box::new(Showcase))).unwrap();
    assert!(dropped.is_empty(), "{dropped:?}");
    assert_eq!(play.tick(), tick);
    play.ticks(30);
    assert!(play.door("StoreDoor").open);
}

#[test]
fn the_hud_shows_the_goals_the_prompt_the_memo_in_hand_and_the_keys() {
    let mut play = OnFoot::start("interaction");
    play.ticks(2);
    assert_eq!(play.open_screens(), ["game://ui/play/hud.ui.json"]);
    assert_eq!(play.shown_text("title"), "상호작용");
    let prompt = |play: &OnFoot| play.view::<InteractionPromptViewModel>();
    let memo = |play: &OnFoot| play.view::<MemoViewModel>();
    let keys = |play: &OnFoot| play.view::<KeyRingViewModel>().keys;
    assert!(!prompt(&play).shown && keys(&play).is_empty());

    play.aim(AT_DESK, "Memo", MEMO);
    let shown = prompt(&play);
    assert!(shown.shown && !memo(&play).shown);
    assert_eq!(shown.text, "prompt.read_memo");
    assert!(shown.position.distance_to(MEMO) < 0.1);

    play.tap_interact();
    play.ticks(2);
    assert!(memo(&play).shown && !prompt(&play).shown);
    assert_eq!(memo(&play).text, "memo.red_key_note");
    let first = &play.view::<GoalsViewModel>().items[0];
    assert!(first.reached && first.text_key == "goal.read_memo");

    play.look_toward(Vec3::Z);
    play.ticks(1);
    assert!(!memo(&play).shown);

    take_key(&mut play);
    play.ticks(1);
    assert_eq!(keys(&play), ["item.red_key"]);
}

#[test]
fn a_new_scene_that_someone_makes_meanwhile_has_no_screen() {
    let mut play = OnFoot::start("interaction");
    play.open_empty_scene("empty").unwrap();
    play.ticks(4);
    assert_eq!(play.open_screens(), [""; 0]);
}

#[test]
fn a_level_that_is_not_played_on_foot_has_no_character_and_no_hud() {
    let mut play = Playtest::before_first_tick(Box::new(Showcase), |config| {
        config.scene = Some("game://scenes/campfire.scene.json".to_owned());
    });
    play.ticks(4);
    assert_eq!(play.find("character"), None);
    assert_eq!(play.open_screens(), [""; 0]);
}
