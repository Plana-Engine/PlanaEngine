use plana_ai::navigation::components::NavigationAgentRuntime;
use plana_core::input::{InputFrame, KeyCode, Keys};
use plana_core::math::{Vec3, WorldPosition, rotation_facing};
use plana_core::string_id::StringId;
use plana_gameplay::interaction::{InteractRequest, Interactable, InteractionActionItem};
use plana_gameplay::save_game::LoadGameRequest;
use plana_gameplay::ui::UiActionRequest;
use plana_physics::character::CharacterMoveInput;
use plana_world::components::{
    Camera, ChildOf, PointLight, SequencePlayer, SequencePlayerRuntime, SpotLight, Transform,
};
use plana_world::entity::EntityId;
use showcase::Showcase;
use showcase::ai_showcase::chaser::{Chaser, ChaserPatrolPoint, ChaserState};
use showcase::escape_showcase::run::EscapeRun;
use showcase::interaction_showcase::keys::KeyPickup;
use showcase::interaction_showcase::sliding_parts::SlidingPart;
use showcase::play::PlayState;
use showcase::play::checkpoints::checkpoint_slot;

use crate::on_foot::{OnFoot, SEC, on_floor};

const AT_KEY: (f64, f64) = (-1.2, -0.1);
const RED_KEY: WorldPosition = WorldPosition::new(-2.25, 0.82, -0.2);
const AT_OFFICE: (f64, f64) = (-5.0, -2.9);
const OFFICE_DOOR: WorldPosition = WorldPosition::new(-5.0, 1.1, -4.0);
const AT_DRAWER: (f64, f64) = (-6.1, -5.8);
const DRAWER: WorldPosition = WorldPosition::new(-7.05, 0.67, -5.75);
const BLUE_KEY: WorldPosition = WorldPosition::new(-7.0, 0.76, -5.75);
/// Behind its shut door.
const IN_START_ROOM: WorldPosition = WorldPosition::new(0.0, 0.0, 7.0);
/// The shadow maps that all the local lights of a scene share.
const LOCAL_SHADOW_VIEWS: usize = 32;

/// The player has the red key, and the chaser is there.
fn with_chaser() -> OnFoot {
    let mut play = OnFoot::start("escape");
    assert_eq!(play.count::<Chaser>(), 0);
    play.use_from(AT_KEY, "RedKey", RED_KEY);
    assert_eq!((play.count::<Chaser>(), play.keys()), (1, vec!["red_key"]));
    play
}

#[test]
fn the_shadows_of_all_its_lights_find_room() {
    let play = OnFoot::start("escape");
    let points = play.world.query::<&PointLight>();
    let spots = play.world.query::<&SpotLight>();
    let points = points.iter().filter(|light| light.cast_shadows).count();
    let spots = spots.iter().filter(|light| light.cast_shadows).count();
    let views = points * 6 + spots;
    assert!((1..=LOCAL_SHADOW_VIEWS).contains(&views), "{views}");
}

#[test]
fn the_first_key_plays_the_reveal_once_while_player_and_chaser_wait() {
    let mut play = OnFoot::start("escape");
    let start = play.named("ChaserStart");
    let reveal_camera = play.named("RevealCamera");
    let is_running = |play: &OnFoot| play.get::<SequencePlayerRuntime>(start).is_running();
    let shows_reveal = |play: &OnFoot| play.get::<Camera>(reveal_camera).is_active;
    play.aim(AT_KEY, "RedKey", RED_KEY);
    play.tap_interact();
    play.ticks(30);
    assert!(is_running(&play) && shows_reveal(&play));

    let chaser = play.named("Chaser");
    let bound = play.get::<SequencePlayer>(start).bindings[&StringId::new("Chaser")];
    assert_eq!(play.world.entities().resolve(&bound), Some(chaser));
    let chaser_before = play.chaser_place();
    let player_before = play.position(play.character());
    play.run(120);
    assert!(is_running(&play));
    assert!(play.chaser_place().distance_to(chaser_before) < 0.05);
    assert!(play.position(play.character()).distance_to(player_before) < 0.05);

    // It takes 7.4 s, of which 2.5 have passed.
    play.ticks(330);
    assert!(!is_running(&play) && !shows_reveal(&play));
    play.ticks(120);
    assert!(play.chaser_place().distance_to(chaser_before) > 0.5);

    let slot = checkpoint_slot();
    play.world.send_request(LoadGameRequest { slot });
    play.ticks(30);
    assert!(play.is_in(PlayState::Playing));
    assert_eq!(play.count::<Chaser>(), 1);
    assert!(!play.is_cutscene_running());
}

#[test]
fn a_game_swap_in_the_tick_of_the_first_key_does_not_lose_the_reveal() {
    let mut play = OnFoot::start("escape");
    play.aim(AT_KEY, "RedKey", RED_KEY);
    play.tap_interact();
    let waits = |play: &OnFoot| {
        let chasers = play.world.query::<&Chaser>();
        chasers.iter().any(|chaser| chaser.waits_for_reveal)
    };
    for _ in 0..SEC {
        if !waits(&play) {
            play.ticks(1);
        }
    }
    assert!(waits(&play));
    let dropped = play.swap_game(Some(Box::new(Showcase))).unwrap();
    assert_eq!(dropped, Vec::<String>::new());
    play.ticks(30);
    assert!(play.is_cutscene_running());
    play.ticks(450);
    assert!(!waits(&play));
}

#[test]
fn the_chaser_patrols_to_where_the_points_of_a_moved_group_stand() {
    let mut play = OnFoot::start("escape");
    let points: Vec<(EntityId, WorldPosition)> = play
        .world
        .query::<(EntityId, &Transform, &ChaserPatrolPoint)>()
        .iter()
        .map(|(point, place, _)| (point, place.position))
        .collect();
    let group = play.world.spawn("PatrolGroup");
    let place = Transform {
        position: on_floor(100.0, 0.0),
        ..Transform::default()
    };
    play.world.insert(group, place);
    let parent = play.world.entities().make_ref(group);
    for &(point, _) in &points {
        let mut place = play.world.get_mut::<Transform>(point).unwrap();
        place.edit(|place| place.position.x -= 100.0);
        play.world.insert(
            point,
            ChildOf {
                parent: Some(parent),
            },
        );
    }
    play.use_from(AT_KEY, "RedKey", RED_KEY);
    play.ticks(2);
    let walk = play.get::<NavigationAgentRuntime>(play.named("Chaser"));
    let destination = walk.destination;
    let is_there = |(_, place): &(EntityId, WorldPosition)| place.distance_to(destination) < 0.5;
    assert!(points.iter().any(is_there), "walks to {destination:?}");
}

#[test]
fn it_hears_the_player_run_behind_a_door_opens_it_and_gives_chase() {
    let mut play = with_chaser();
    let chaser = play.named("Chaser");
    play.teleport(chaser, on_floor(0.0, 3.0), rotation_facing(Vec3::X));
    play.move_character(on_floor(0.0, 6.5));
    play.ticks(2);
    play.look_toward(Vec3::Z);
    play.run(20);
    play.until_chaser_is_in(ChaserState::Search, 30);
    let mut door_opened = false;
    for _ in 0..20 * SEC {
        play.ticks(1);
        door_opened |= play.door("StartDoor").open;
        if play.is_in(PlayState::Caught) || play.chaser_state() == ChaserState::Chase {
            assert!(door_opened);
            return;
        }
    }
    panic!("the chaser stands at {:?}", play.chaser_place());
}

/// Whether the chaser, with its back to the player, goes to search when the player opens the door of the store.
fn hears_store_door(chaser_at: WorldPosition) -> bool {
    let mut play = with_chaser();
    play.aim((0.0, -2.9), "StoreDoor", WorldPosition::new(0.0, 1.1, -4.0));
    let away = chaser_at.offset_from(on_floor(0.0, -2.9)).as_vec3();
    let chaser = play.named("Chaser");
    play.teleport(chaser, chaser_at, rotation_facing(away));
    play.ticks(1);
    assert_eq!(play.chaser_state(), ChaserState::Patrol);
    play.tap_interact();
    play.ticks(3);
    play.chaser_state() == ChaserState::Search
}

#[test]
fn it_hears_a_door_used_as_far_to_both_sides_but_not_through_a_wall() {
    for x in [-3.5, 3.5] {
        assert!(hears_store_door(on_floor(x, -3.0)), "{x}");
        assert!(!hears_store_door(on_floor(x * 1.5, -3.0)), "{x}");
    }
    assert!(!hears_store_door(on_floor(1.5, -0.4)));
}

#[test]
fn a_catch_loads_the_checkpoint_of_the_last_key() {
    let mut play = with_chaser();
    let at_key = play.position(play.character());
    play.stand_before_chaser();
    let walk = play.get::<CharacterMoveInput>(play.named("Chaser"));
    assert_eq!(walk.move_input.length(), 0.0);

    play.ticks(150);
    assert!(play.is_in(PlayState::Playing));
    assert_eq!((play.count::<Chaser>(), play.count::<KeyPickup>()), (1, 0));
    assert_eq!(play.keys(), ["red_key"]);
    let back = play.position(play.character());
    assert!(back.distance_to(at_key) < 0.5, "{back:?}");
}

#[test]
fn a_catch_starts_the_level_again_when_the_checkpoint_file_is_gone() {
    let mut play = with_chaser();
    std::fs::remove_file(play.saves.path().join("save/checkpoint.save.json")).unwrap();
    play.stand_before_chaser();
    play.ticks(150);
    assert!(play.is_in(PlayState::Playing));
    assert_eq!((play.count::<Chaser>(), play.keys().len()), (0, 0));
}

fn take_both_keys() -> OnFoot {
    let mut play = with_chaser();
    play.use_from(AT_OFFICE, "OfficeDoor", OFFICE_DOOR);
    play.use_from(AT_DRAWER, "OfficeDrawer", DRAWER);
    play.look_at(BLUE_KEY);
    play.ticks(1);
    play.tap_interact();
    play.ticks(2);
    assert_eq!(play.keys(), ["red_key", "blue_key"]);
    play
}

#[test]
fn a_checkpoint_loads_in_a_new_run_with_its_keys_doors_and_drawer() {
    let first = take_both_keys();
    assert!(first.door("OfficeDoor").open);
    let played_sec = first.shown::<EscapeRun>().play_sec;

    let saves = first.saves.path().join("save");
    let mut again = OnFoot::with("escape", |config| config.files.save_folder = Some(saves));
    let slot = checkpoint_slot();
    again.world.send_request(LoadGameRequest { slot });
    again.ticks(SEC);
    assert!(again.is_in(PlayState::Playing));
    assert_eq!(
        (again.count::<Chaser>(), again.count::<KeyPickup>()),
        (1, 0)
    );
    assert_eq!(again.keys(), ["red_key", "blue_key"]);
    let office = again.door("OfficeDoor");
    assert!(office.unlocked && office.open);
    assert!(!again.door("ExitDoor").unlocked);
    let drawer = again.get::<SlidingPart>(again.named("OfficeDrawer"));
    assert!(drawer.open && drawer.opened_before);
    let at = again.position(again.character());
    let from_drawer_m = at.distance_to(on_floor(AT_DRAWER.0, AT_DRAWER.1));
    assert!(from_drawer_m < 1.0, "{at:?}");
    let since_sec = again.shown::<EscapeRun>().play_sec - played_sec;
    assert!((0.0..1.1).contains(&since_sec), "{since_sec}");
}

#[test]
fn a_play_since_a_checkpoint_replays_the_same_in_another_engine() {
    let mut play = with_chaser();
    let slot = checkpoint_slot();
    for _ in 0..2 {
        play.world.send_request(LoadGameRequest { slot });
        play.ticks(SEC);
    }
    let replay = play.build_replay().unwrap();

    let mut again = OnFoot::start("escape");
    again.start_replay(&replay, Some(0.0)).unwrap();
    while again.is_replaying() {
        again.ticks(1);
    }
    assert_eq!(again.tick(), play.tick());
    assert_eq!(again.simulation_state_hash(), play.simulation_state_hash());
}

/// Runs into the exit until the yard is there.
fn leave(play: &mut OnFoot) {
    play.move_character(on_floor(5.0, -5.0));
    play.look_toward(Vec3::NEG_Z);
    for _ in 0..2 * SEC {
        if play.world.scene_name == "escape" {
            play.run(1);
        }
    }
    play.ticks(2);
    assert_eq!(play.world.scene_name, "outside");
}

#[test]
fn a_rewind_brings_back_the_moment_and_the_game_goes_on_from_there() {
    let mut play = take_both_keys();
    // The teleports before this are not recorded; the next keyframe has their result.
    play.ticks(10 * SEC);
    let (tick, hash) = (play.tick(), play.simulation_state_hash());
    let taken_sec = play.rewind_position().length_sec;
    play.run(SEC);
    assert_ne!(play.simulation_state_hash(), hash);

    play.rewind_to(taken_sec).unwrap();
    while play.is_replaying() {
        play.step_frames(1).unwrap();
    }
    assert_eq!((play.tick(), play.simulation_state_hash()), (tick, hash));
    assert_eq!(play.keys(), ["red_key", "blue_key"]);

    play.set_paused(false);
    leave(&mut play);
}

#[test]
fn the_yard_tells_the_time_and_its_door_starts_a_new_run() {
    let mut play = take_both_keys();
    leave(&mut play);
    let play_sec = play.shown::<EscapeRun>().play_sec;
    play.ticks(SEC);
    assert_eq!(play.shown::<EscapeRun>().play_sec, play_sec);
    assert_eq!(play.shown_text("title"), "탈출 성공");
    let seconds = play_sec as u32;
    let told = format!("{}분 {}초", seconds / 60, seconds % 60);
    assert_eq!(play.shown_text("run_time_text"), told);
    assert!(play.is_ui_shown("run_time"));

    play.move_character(on_floor(0.0, 9.0));
    play.ticks(10);
    assert_eq!(play.world.scene_name, "escape");
    assert!(play.shown::<EscapeRun>().play_sec < 1.0);
    assert_eq!((play.count::<Chaser>(), play.keys().len()), (0, 0));
}

#[test]
fn a_key_taken_with_the_chaser_at_hand_does_not_load_into_the_same_catch() {
    // Within its reach the round ends in the tick in which the key is taken, just outside it soon after.
    for chaser_away_m in [1.1, 1.6] {
        let mut play = with_chaser();
        let chaser_start = play.position(play.named("ChaserStart"));
        let character = play.character();
        let player = on_floor(5.0, 3.0);
        play.move_character(player);
        let key = play.world.spawn("SecondKey");
        let place = Transform {
            position: player.translated(Vec3::new(0.0, 1.0, -0.5)),
            ..Transform::default()
        };
        play.world.insert(key, place);
        let pickup = KeyPickup {
            key: StringId::new("blue_key"),
            ..KeyPickup::default()
        };
        play.world.insert(key, pickup);
        let take = InteractionActionItem {
            action: StringId::new("take"),
            prompt: "prompt.take_blue_key".to_owned(),
            ..InteractionActionItem::default()
        };
        let interactable = Interactable {
            actions: vec![take],
            ..Interactable::default()
        };
        play.world.insert(key, interactable);
        play.ticks(1);
        let behind = player.translated(Vec3::new(-chaser_away_m, 0.0, 0.0));
        let chaser = play.named("Chaser");
        play.teleport(chaser, behind, rotation_facing(Vec3::X));
        let entities = play.world.entities();
        let request = InteractRequest {
            interactor: entities.make_ref(character),
            target: entities.make_ref(key),
            action: Some(StringId::new("take")),
        };
        play.world.send_request(request);
        play.ticks(1);
        assert!(!play.world.entities().is_alive(key));
        for _ in 0..4 * SEC {
            if !play.is_in(PlayState::Caught) {
                play.ticks(1);
            }
        }
        assert!(play.is_in(PlayState::Caught), "{chaser_away_m}");

        play.ticks(150);
        assert!(play.is_in(PlayState::Playing));
        assert!(play.chaser_place().distance_to(chaser_start) < 3.0);
        play.ticks(2 * SEC);
        assert!(play.is_in(PlayState::Playing));
    }
}

#[test]
fn a_patrol_goes_on_in_the_start_room_out_of_sight() {
    let mut play = with_chaser();
    play.move_character(IN_START_ROOM);
    for _ in 0..40 * SEC {
        play.ticks(1);
        assert_eq!(play.chaser_state(), ChaserState::Patrol);
    }
}

fn press_escape(play: &mut OnFoot) {
    let mut keys = Keys::default();
    keys.down.insert(KeyCode::Escape);
    keys.add_changes_since(Keys::default().down);
    play.platform().inject_input(InputFrame {
        keys,
        injected: true,
        ..InputFrame::default()
    });
    play.step_frames(1).unwrap();
}

fn choose(play: &mut OnFoot, action: &str) {
    play.world.send_request(UiActionRequest {
        action: StringId::new(action),
        ..UiActionRequest::default()
    });
    play.step_frames(1).unwrap();
}

#[test]
fn the_pause_menu_stops_the_run_until_it_is_left() {
    let mut play = with_chaser();
    let choose_resume = |play: &mut OnFoot| choose(play, "pause.resume");
    for leave_menu in [press_escape, choose_resume] {
        press_escape(&mut play);
        play.ticks(2);
        assert!(play.is_ui_shown("pause_root"));
        assert!(!play.platform().should_quit());
        let moment = |play: &OnFoot| {
            let at = play.position(play.character());
            (play.shown::<EscapeRun>().play_sec, at, play.chaser_place())
        };
        let paused_at = moment(&play);
        play.run(2 * SEC);
        assert_eq!(moment(&play), paused_at);

        leave_menu(&mut play);
        play.ticks(2);
        assert!(play.is_in(PlayState::Playing));
        play.run(SEC);
        assert!(play.shown::<EscapeRun>().play_sec > paused_at.0);
        assert_ne!(moment(&play).1, paused_at.1);
        assert_ne!(moment(&play).2, paused_at.2);
    }
}

#[test]
fn the_pause_menu_ends_the_game_and_the_yard_has_it_too() {
    let mut play = take_both_keys();
    leave(&mut play);
    press_escape(&mut play);
    play.ticks(2);
    assert!(play.is_ui_shown("pause_root"));
    assert!(!play.platform().should_quit());
    choose(&mut play, "pause.quit");
    assert!(play.platform().should_quit());
}

#[test]
fn the_menu_key_ends_a_level_without_a_pause_menu() {
    let mut play = OnFoot::start("interaction");
    press_escape(&mut play);
    assert!(play.platform().should_quit());
}
