use horror_sample::HorrorSample;
use horror_sample::checkpoints::checkpoint_slot;
use horror_sample::doors::Door;
use horror_sample::drawers::Drawer;
use horror_sample::flow::HorrorState;
use horror_sample::hud::HorrorHud;
use horror_sample::keys::{KeyPickup, KeyRing};
use horror_sample::memos::{Memo, MemoLog};
use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::interaction::Interactor;
use plana_gameplay::save_game::LoadGameRequest;
use plana_gameplay::ui::UiActionRequest;
use plana_physics::character::CharacterMoveInput;
use plana_world::Component;
use plana_world::components::{AmbientSound, PointLight, ReverbZone, SpotLight, Transform};

use crate::hotel::{AT_KEY, Hotel, on_floor};

fn count<T: Component>(hotel: &Hotel) -> usize {
    hotel.world.query::<&T>().iter().count()
}

/// The shadow maps that all the local lights of a scene share.
const LOCAL_SHADOW_VIEWS: usize = 32;

#[test]
fn the_hotel_opens_on_the_title_with_everything_in_it() {
    let hotel = Hotel::at_title();
    assert!(hotel.is_in(HorrorState::Title));
    assert_eq!(count::<Door>(&hotel), 16);
    assert_eq!(
        hotel.door("OfficeDoor").required_key,
        StringId::named("office_key")
    );
    assert_eq!(
        hotel.door("KitchenDoor").required_key,
        StringId::named("access_card")
    );
    assert!(!hotel.door("OfficeDoor").open);
    assert_eq!(
        (count::<KeyPickup>(&hotel), count::<KeyRing>(&hotel)),
        (1, 1)
    );
    assert_eq!((count::<Memo>(&hotel), count::<Drawer>(&hotel)), (3, 1));
    assert_eq!(count::<ReverbZone>(&hotel), 12);
    assert_eq!(count::<AmbientSound>(&hotel), 2);
    assert_eq!(hotel.keys(), Vec::<&str>::new());
    assert!(hotel.world.has::<Interactor>(hotel.character()));

    let points = hotel.world.query::<&PointLight>();
    let spots = hotel.world.query::<&SpotLight>();
    assert!(points.iter().all(|light| light.cast_shadows));
    assert!(spots.iter().all(|light| light.cast_shadows));
    let views = points.iter().count() * 6 + spots.iter().count();
    assert!((1..=LOCAL_SHADOW_VIEWS).contains(&views), "{views}");
}

/// Walks to the lobby door and opens it.
fn open_lobby_door() -> Hotel {
    let mut hotel = Hotel::in_round();
    let door = hotel.named("LobbyDoor");
    let closed = hotel.get::<Transform>(door).rotation;
    hotel.walk(40);
    hotel.ticks(20);
    assert_eq!(hotel.focused(), Some(door));
    assert_eq!(hotel.focus().selected_action, StringId::named("open"));
    assert_eq!(hotel.focus().prompt, "prompt.open_door");
    hotel.interact();
    assert!(hotel.door("LobbyDoor").open);
    let open = hotel.get::<Transform>(door).rotation;
    assert!(open.dot(closed).abs() < 0.9);
    hotel
}

#[test]
fn an_opened_door_stays_open_when_the_game_is_swapped() {
    let mut hotel = open_lobby_door();
    let tick = hotel.tick();
    let dropped = hotel.swap_game(Some(Box::new(HorrorSample))).unwrap();
    assert!(dropped.is_empty(), "{dropped:?}");
    assert_eq!(hotel.tick(), tick);
    assert!(hotel.is_in(HorrorState::Playing) && hotel.door("LobbyDoor").open);
    hotel.ticks(30);
    assert!(hotel.door("LobbyDoor").open);
}

#[test]
fn the_office_stays_locked_until_the_player_brings_its_key() {
    const AT_OFFICE: (f64, f64) = (-9.0, -4.9);
    let mut hotel = Hotel::in_round();
    let key = hotel.named("OfficeKeyItem");
    hotel.stand_and_aim_at(AT_OFFICE, "OfficeDoor");
    assert_eq!(hotel.focus().prompt, "prompt.open_door");
    hotel.interact();
    assert!(!hotel.door("OfficeDoor").open);

    hotel.take_office_key();
    assert!(!hotel.world.entities().is_alive(key));
    assert_eq!(hotel.keys(), ["office_key"]);

    hotel.stand_and_aim_at(AT_OFFICE, "OfficeDoor");
    assert_eq!(hotel.focus().prompt, "prompt.unlock_door");
    hotel.interact();
    let door = hotel.door("OfficeDoor");
    assert!(door.open && door.unlocked);
}

fn take_access_card(hotel: &mut Hotel) {
    let card = hotel.key_on_the_floor("access_card").unwrap();
    hotel.aim_at(card, WorldPosition::new(-13.15, 0.75, -8.0));
    hotel.interact();
    assert_eq!(hotel.keys(), ["office_key", "access_card"]);
}

#[test]
fn a_player_escapes_through_the_loading_dock_by_input_alone() {
    let mut hotel = Hotel::in_round();
    hotel.run_to(0.0, 7.5);
    hotel.use_at("LobbyDoor", 0.0, 1.2, 6.0);
    for (x, z) in [(0.0, 5.0), (-13.0, 5.0), (-13.0, -5.0), (0.0, -5.2)] {
        hotel.run_to(x, z);
    }
    hotel.use_at("BarDoor", 0.0, 1.2, -4.0);
    hotel.run_to(0.0, -2.0);
    hotel.use_at("OfficeKeyItem", 0.0, 0.85, -1.0);
    assert_eq!(hotel.chaser_count(), 1);
    hotel.run_to(0.0, -5.0);
    hotel.run_to(-9.0, -5.0);
    hotel.use_at("OfficeDoor", -9.0, 1.2, -6.0);
    hotel.run_to(-9.0, -7.6);
    hotel.run_to(-12.5, -8.0);
    hotel.use_at("ManagerMemoItem", -13.8, 0.83, -8.0);
    hotel.run_to(-12.0, -8.0);
    hotel.use_at("OfficeDrawer", -13.25, 0.64, -8.0);
    take_access_card(&mut hotel);
    for (x, z) in [(-9.0, -7.6), (-9.0, -5.0), (-13.0, -5.0), (-12.9, 0.0)] {
        hotel.run_to(x, z);
    }
    hotel.use_at("KitchenDoor", -14.0, 1.2, 0.0);
    hotel.run_to(-16.0, 0.0);
    hotel.run_to(-16.0, 3.0);
    hotel.use_at("LoadingDockDoor", -18.0, 1.2, 3.0);
    assert!(!hotel.tries_to_run_to(-20.0, 3.0));
    assert!(hotel.is_in(HorrorState::Escaped));
    let memos = hotel.get::<MemoLog>(hotel.character());
    assert_eq!(memos.read, [StringId::new("night_manager_note")]);

    // The escaped screen sends it when the ending video ends.
    hotel.world.send_request(UiActionRequest {
        action: StringId::new("horror.ending_done"),
        ..UiActionRequest::default()
    });
    hotel.ticks(4);
    assert!(hotel.is_in(HorrorState::Title));
}

#[test]
fn the_first_key_brings_the_chaser_and_a_catch_loads_the_checkpoint() {
    let mut hotel = Hotel::at_title();
    let key = hotel.named("OfficeKeyItem");
    // The press that starts the round takes no key, although the player looks at one.
    hotel.stand_and_aim_at(AT_KEY, "OfficeKeyItem");
    hotel.start_round();
    assert!(hotel.world.entities().is_alive(key));
    assert_eq!(hotel.chaser_count(), 0);

    hotel.take_office_key();
    assert_eq!(hotel.chaser_count(), 1);
    let chaser = hotel.named("Chaser");
    let place = hotel.get::<Transform>(chaser);
    let in_front = place.position.translated(place.forward());
    hotel.move_character(on_floor(in_front.x, in_front.z));
    hotel.ticks(2);
    assert!(hotel.is_in(HorrorState::Caught));
    let walk = hotel.get::<CharacterMoveInput>(chaser);
    assert_eq!(walk.move_input.length(), 0.0);

    hotel.ticks(150);
    assert!(hotel.is_in(HorrorState::Playing));
    assert_eq!((hotel.chaser_count(), count::<KeyPickup>(&hotel)), (1, 0));
    assert_eq!(hotel.keys(), ["office_key"]);
    let back = hotel.position(hotel.character());
    assert!(
        (back.x - AT_KEY.0).hypot(back.z - AT_KEY.1) < 0.5,
        "{back:?}"
    );
}

#[test]
fn a_checkpoint_loads_in_a_new_run_with_its_keys_doors_and_drawer() {
    let mut hotel = Hotel::in_round();
    hotel.take_office_key();
    hotel.move_character(on_floor(-9.0, -5.0));
    hotel.ticks(2);
    hotel.use_at("OfficeDoor", -9.0, 1.2, -6.0);
    hotel.run_to(-9.0, -7.6);
    hotel.run_to(-12.0, -8.0);
    hotel.use_at("OfficeDrawer", -13.25, 0.64, -8.0);
    take_access_card(&mut hotel);
    assert!(hotel.door("OfficeDoor").open);

    let saves = hotel.saves.path().join("save");
    let mut again = Hotel::with(|config| config.files.save_folder = Some(saves));
    assert!(again.is_in(HorrorState::Title));
    let slot = checkpoint_slot();
    again.world.send_request(LoadGameRequest { slot });
    again.ticks(60);
    assert!(again.is_in(HorrorState::Playing));
    assert_eq!((again.chaser_count(), count::<KeyPickup>(&again)), (1, 0));
    assert_eq!(again.keys(), ["office_key", "access_card"]);
    let office = again.door("OfficeDoor");
    assert!(office.unlocked && office.open);
    assert!(!again.door("KitchenDoor").unlocked);
    let drawer = again.get::<Drawer>(again.named("OfficeDrawer"));
    assert!(drawer.open && drawer.opened_before);
    let at = again.position(again.character());
    assert!((at.x + 12.0).hypot(at.z + 8.0) < 1.0, "{at:?}");
}

#[test]
fn a_catch_starts_the_round_again_when_the_checkpoint_file_is_gone() {
    let mut hotel = Hotel::with_chaser();
    std::fs::remove_file(hotel.saves.path().join("save/checkpoint.save.json")).unwrap();
    let chaser = hotel.get::<Transform>(hotel.named("Chaser"));
    let in_front = chaser.position.translated(chaser.forward());
    hotel.move_character(on_floor(in_front.x, in_front.z));
    hotel.ticks(2);
    assert!(hotel.is_in(HorrorState::Caught));
    hotel.ticks(150);
    assert!(hotel.is_in(HorrorState::Playing));
    assert_eq!((hotel.chaser_count(), hotel.keys().len()), (0, 0));
}

#[test]
fn a_play_since_a_checkpoint_replays_the_same_in_another_engine() {
    let mut hotel = Hotel::with_chaser();
    let slot = checkpoint_slot();
    for _ in 0..2 {
        hotel.world.send_request(LoadGameRequest { slot });
        hotel.ticks(60);
    }
    let replay = hotel.build_replay().unwrap();

    let mut again = Hotel::at_title();
    again.start_replay(&replay, Some(0.0)).unwrap();
    while again.is_replaying() {
        again.ticks(1);
    }
    assert_eq!(again.tick(), hotel.tick());
    assert_eq!(again.simulation_state_hash(), hotel.simulation_state_hash());
}

#[test]
fn the_hud_shows_the_prompt_the_memo_in_hand_and_the_keys() {
    let mut hotel = Hotel::in_round();
    let hud = |hotel: &Hotel| hotel.world.resource::<HorrorHud>().unwrap().clone();
    assert!(!hud(&hotel).prompt_shown && hud(&hotel).keys.is_empty());

    let memo = WorldPosition::new(3.0, 0.83, 8.5);
    hotel.run_to(3.0, 7.4);
    hotel.aim_at(hotel.named("FrontDeskMemoItem"), memo);
    let shown = hud(&hotel);
    assert!(shown.prompt_shown && !shown.memo_shown);
    assert_eq!(shown.prompt, "prompt.read_memo");
    assert!(shown.prompt_position.distance_to(memo) < 0.1);

    hotel.interact();
    let shown = hud(&hotel);
    assert!(shown.memo_shown && !shown.prompt_shown);
    assert_eq!(shown.memo_text, "memo.front_desk_note");

    hotel.look_toward(Vec3::NEG_Z);
    hotel.ticks(1);
    assert!(!hud(&hotel).memo_shown);

    hotel.take_office_key();
    assert_eq!(hud(&hotel).keys, ["item.office_key"]);
}

#[test]
fn every_state_opens_its_screen_and_the_ending_leads_back_to_the_title() {
    const TITLE: &str = "game://ui/title.ui.json";
    let mut hotel = Hotel::at_title();
    hotel.ticks(2);
    assert_eq!(hotel.open_screens(), [TITLE]);
    assert_eq!(hotel.shown_text("title_heading"), "불 꺼진 호텔");
    assert_eq!(hotel.shown_text("howto_heading"), "조작법");
    assert_eq!(hotel.shown_text("title_hint_start"), "시작");
    for (node, key) in [
        ("title_hint_start_key", "e"),
        ("title_hint_settings_key", "escape"),
    ] {
        let image = format!("engine://ui/input_prompts/keyboard/{key}.png");
        assert_eq!(hotel.shown_image(node), image);
    }

    hotel.start_round();
    hotel.ticks(1);
    assert_eq!(hotel.open_screens(), ["game://ui/hud.ui.json"]);
    assert_eq!(hotel.shown_text("keys_heading"), "가진 것");
    assert!(!hotel.is_ui_shown("prompt"));

    for (state, screen, node, text) in [
        (
            HorrorState::Caught,
            "game://ui/caught.ui.json",
            "caught_heading",
            "잡혔습니다",
        ),
        (
            HorrorState::Escaped,
            "game://ui/escaped.ui.json",
            "ending_skip_text",
            "건너뛰기",
        ),
    ] {
        let change = plana_gameplay::game_state::GameStateChangeRequest::to(state);
        hotel.world.send_request(change);
        hotel.ticks(2);
        assert_eq!(hotel.open_screens(), [screen]);
        assert_eq!(hotel.shown_text(node), text);
    }

    // What the ending video sends when it ends or is skipped.
    hotel.world.send_request(UiActionRequest {
        action: StringId::new("horror.ending_done"),
        ..UiActionRequest::default()
    });
    hotel.ticks(4);
    assert!(hotel.is_in(HorrorState::Title));
    assert_eq!(hotel.open_screens(), [TITLE]);

    // A new level that someone makes in the Editor meanwhile.
    hotel.start_round();
    hotel.open_empty_scene("empty").unwrap();
    assert_eq!(hotel.open_screens(), [""; 0]);
    hotel.ticks(4);
    assert_eq!(hotel.open_screens(), [""; 0]);
}
