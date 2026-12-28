use horror_sample::chaser::{Chaser, ChaserState};
use horror_sample::doors::{CLOSE, Door, DoorChange, OPEN};
use horror_sample::drawers::{Drawer, DrawerChange};
use horror_sample::hiding::HidingSpot;
use horror_sample::hud::key_text_key;
use horror_sample::keys::KeyRing;
use horror_sample::memos::{MemoLog, memo_text_key};
use plana_ai::navigation::components::{NavigationAgentRuntime, NavigationAgentStatus};
use plana_core::math::WorldPosition;
use plana_core::string_id::StringId;

fn id(text: &str) -> StringId {
    StringId::new(text)
}
fn at(x: f64, y: f64, z: f64) -> WorldPosition {
    WorldPosition::new(x, y, z)
}

#[test]
fn a_key_goes_on_the_ring_once_and_opens_only_its_own_door() {
    let mut ring = KeyRing::default();
    ring.add(id("office_key"));
    ring.add(id("office_key"));
    assert_eq!(ring.keys, [id("office_key")]);
    assert!(ring.has(id("office_key")) && !ring.has(id("access_card")));

    let mut plain = Door::default();
    let (open, close) = (id(OPEN), id(CLOSE));
    assert_eq!(plain.apply(open, None), Some(DoorChange::Opened));
    // Asking twice never closes it.
    assert_eq!(plain.apply(open, None), None);
    assert!(plain.open);
    assert_eq!(plain.apply(close, None), Some(DoorChange::Closed));
    assert!(!plain.open && !plain.unlocked);
    assert_eq!(plain.apply(close, None), None);

    let with_key = |key| Door {
        required_key: Some(id(key)),
        ..Door::default()
    };
    let mut kitchen = with_key("access_card");
    assert!(!kitchen.can_operate(None));
    assert_eq!(kitchen.apply(open, Some(&ring)), Some(DoorChange::Locked));
    assert!(!kitchen.open && !kitchen.unlocked);

    let mut office = with_key("office_key");
    assert_eq!(office.apply(open, Some(&ring)), Some(DoorChange::Opened));
    assert!(office.open && office.unlocked);
    assert_eq!(office.apply(close, None), Some(DoorChange::Closed));
    assert_eq!(office.apply(open, None), Some(DoorChange::Opened));
}

#[test]
fn a_drawer_shows_its_contents_once_and_a_memo_is_logged_once() {
    let mut drawer = Drawer::default();
    let (open, close) = (id(OPEN), id(CLOSE));
    assert_eq!(drawer.apply(open), Some(DrawerChange::OpenedFirstTime));
    assert!(drawer.open && drawer.opened_before);
    assert_eq!(drawer.apply(open), None);
    assert_eq!(drawer.apply(close), Some(DrawerChange::Closed));
    assert_eq!(drawer.apply(open), Some(DrawerChange::Opened));

    let mut log = MemoLog::default();
    let notes = ["kitchen_note", "night_manager_note"].map(id);
    assert!(log.add(notes[0]) && !log.add(notes[0]) && log.add(notes[1]));
    assert_eq!(log.read, notes);
}

#[test]
fn keys_and_memos_have_a_text_in_the_string_table() {
    assert_eq!(key_text_key(id("office_key")), "item.office_key");
    assert_eq!(memo_text_key(id("kitchen_note")), "memo.kitchen_note");
}

#[test]
fn the_state_of_the_chaser_sets_its_pace_and_whether_it_opens_a_hiding_spot() {
    let states = ["chase", "search", "patrol", ""].map(|state| ChaserState::of(Some(id(state))));
    let [chase, search, patrol, unset] = states;
    assert_eq!(
        (chase, search, patrol, unset),
        (
            ChaserState::Chase,
            ChaserState::Search,
            ChaserState::Patrol,
            ChaserState::Patrol
        )
    );
    let chaser = Chaser::default();
    let speeds = [chase, patrol, search].map(|state| chaser.speed_mps(state));
    assert_eq!(speeds, [1.9, 1.2, 1.2]);

    let spot = HidingSpot::default();
    assert!(spot.is_opened_by(chase, 2.2) && spot.is_opened_by(search, 0.4));
    assert!(!spot.is_opened_by(chase, 2.3) && !spot.is_opened_by(patrol, 0.4));
}

#[test]
fn the_chaser_catches_within_its_reach_whatever_the_height() {
    let chaser = Chaser::default();
    let origin = WorldPosition::default();
    assert!(chaser.is_catching(origin, at(1.1, 0.0, 0.0)));
    assert!(chaser.is_catching(origin, at(0.0, 1.7, 1.2)));
    assert!(!chaser.is_catching(origin, at(1.0, 0.0, 0.7)));
    let long_arms = Chaser {
        catch_distance_m: 5.0,
        ..Chaser::default()
    };
    assert!(long_arms.is_catching(at(1.0, 0.0, 1.0), at(4.0, 0.0, 5.0)));
    assert!(!long_arms.is_catching(at(1.0, 0.0, 1.0), at(4.0, 0.0, 5.5)));
}

#[test]
fn a_search_goes_to_where_the_player_was_lost_and_then_around_it() {
    let spot = |search_spot| {
        let chaser = Chaser {
            search_spot,
            last_known_position: at(8.0, 0.0, 4.0),
            ..Chaser::default()
        };
        chaser.search_position()
    };
    let places = [
        at(8.0, 0.0, 4.0),
        at(8.0, 0.0, 2.0),
        at(10.0, 0.0, 4.0),
        at(8.0, 0.0, 6.0),
        at(6.0, 0.0, 4.0),
        at(8.0, 0.0, 2.0),
    ];
    assert_eq!([0, 1, 2, 3, 4, 5].map(spot), places);
}

#[test]
fn a_search_goes_on_only_once_the_walk_there_has_stopped() {
    let next = |state, search_spot, has_ended| {
        let mut chaser = Chaser {
            search_spot,
            ..Chaser::default()
        };
        let walk = NavigationAgentRuntime {
            status: if has_ended {
                NavigationAgentStatus::Arrived
            } else {
                NavigationAgentStatus::Moving
            },
            destination: chaser.search_position(),
            ..NavigationAgentRuntime::default()
        };
        chaser.update_search_spot(state, Some(&walk));
        chaser.search_spot
    };
    let search = ChaserState::Search;
    assert_eq!([0, 2, 4].map(|spot| next(search, spot, true)), [1, 3, 1]);
    assert_eq!([0, 3].map(|spot| next(search, spot, false)), [0, 3]);
    assert_eq!(next(ChaserState::Chase, 3, true), 0);
    assert_eq!(next(ChaserState::Patrol, 2, false), 0);
}

#[test]
fn a_walk_has_ended_at_a_place_when_it_went_there_and_stopped() {
    let spot = at(8.0, 0.0, 4.0);
    let nearby = at(8.0, 0.0, 5.0);
    let chaser = Chaser::default();
    let walk = |status| NavigationAgentRuntime {
        status,
        destination: spot,
        ..NavigationAgentRuntime::default()
    };
    for (status, has_ended) in [
        (NavigationAgentStatus::Arrived, true),
        (NavigationAgentStatus::Unreachable, true),
        (NavigationAgentStatus::Moving, false),
        (NavigationAgentStatus::Idle, false),
    ] {
        assert_eq!(
            chaser.has_walk_ended_at(Some(&walk(status)), spot),
            has_ended
        );
    }
    assert!(!chaser.has_walk_ended_at(None, spot));
    let arrived = walk(NavigationAgentStatus::Arrived);
    assert!(!chaser.has_walk_ended_at(Some(&arrived), nearby));
    let patient = Chaser {
        retarget_m: 1.5,
        ..Chaser::default()
    };
    assert!(patient.has_walk_ended_at(Some(&arrived), nearby));
}
