use horror_sample::chaser::{Chaser, ChaserPatrolPoint, ChaserState};
use horror_sample::flow::HorrorState;
use horror_sample::hiding::HidingSpot;
use horror_sample::keys::KeyPickup;
use plana_ai::behavior::BehaviorRuntime;
use plana_ai::navigation::components::NavigationAgentRuntime;
use plana_ai::perception::NoiseRequest;
use plana_core::math::{Quat, Vec3, WorldPosition, rotation_facing};
use plana_core::string_id::StringId;
use plana_gameplay::interaction::{InteractRequest, Interactable, InteractionActionItem};
use plana_world::components::{ChildOf, Transform};
use plana_world::entity::EntityId;

use crate::hotel::{AT_START, Hotel, on_floor};

const SEC: u64 = 60;

#[test]
fn the_chaser_patrols_to_where_the_points_of_a_moved_group_stand() {
    let mut hotel = Hotel::in_round();
    let points: Vec<(EntityId, WorldPosition)> = hotel
        .world
        .query::<(EntityId, &Transform, &ChaserPatrolPoint)>()
        .iter()
        .map(|(point, place, _)| (point, place.position))
        .collect();
    let group = hotel.world.spawn("PatrolGroup");
    let place = Transform {
        position: on_floor(100.0, 0.0),
        ..Transform::default()
    };
    hotel.world.insert(group, place);
    let parent = hotel.world.entities().make_ref(group);
    for &(point, _) in &points {
        let mut place = hotel.world.get_mut::<Transform>(point).unwrap();
        place.edit(|place| place.position.x -= 100.0);
        hotel.world.insert(
            point,
            ChildOf {
                parent: Some(parent),
            },
        );
    }
    hotel.take_office_key();
    let walk = hotel.get::<NavigationAgentRuntime>(hotel.named("Chaser"));
    let destination = walk.destination;
    let is_there = |(_, place): &(EntityId, WorldPosition)| place.distance_to(destination) < 0.5;
    assert!(points.iter().any(is_there), "walks to {destination:?}");
}

#[test]
fn it_patrols_chases_what_it_sees_searches_where_it_lost_it_and_patrols_again() {
    let mut hotel = Hotel::with_chaser();
    hotel.move_character(AT_START);
    hotel.ticks(SEC);
    assert_eq!(hotel.chaser_state(), ChaserState::Patrol);
    let start = hotel.chaser_place();
    hotel.ticks(3 * SEC);
    assert_eq!(hotel.chaser_state(), ChaserState::Patrol);
    let on_patrol = hotel.chaser_place();
    assert!(on_patrol.z < -4.0 && on_patrol.x < start.x, "{on_patrol:?}");

    hotel.move_character(on_floor(on_patrol.x - 5.0, -5.0));
    hotel.until_chaser_is_in(ChaserState::Chase, 5);
    hotel.move_character(AT_START);
    hotel.ticks(2 + 7 * SEC);
    assert_eq!(hotel.chaser_state(), ChaserState::Chase);
    hotel.until_chaser_is_in(ChaserState::Search, 90);
    hotel.ticks(14 * SEC);
    assert_eq!(hotel.chaser_state(), ChaserState::Search);
    hotel.until_chaser_is_in(ChaserState::Patrol, 90);
    assert!(hotel.is_in(HorrorState::Playing));
}

#[test]
fn it_hears_the_player_run_behind_a_door_opens_it_and_gives_chase() {
    let mut hotel = Hotel::with_chaser();
    hotel.move_character(on_floor(15.5, -4.0));
    hotel.ticks(2);
    hotel.run_to(15.5, -2.0);
    assert_eq!(hotel.chaser_state(), ChaserState::Search);
    let mut door_opened = false;
    for _ in 0..20 * SEC {
        hotel.ticks(1);
        door_opened |= hotel.door("LaundryDoor").open;
        if hotel.chaser_state() == ChaserState::Chase || hotel.is_in(HorrorState::Caught) {
            assert!(door_opened);
            return;
        }
    }
    panic!("the chaser stands at {:?}", hotel.chaser_place());
}

/// Whether the chaser, with its back to the player, goes to search when the player tries the door from the corridor.
fn hears_door(door: &str, (x, z): (f64, f64), chaser_at: WorldPosition) -> bool {
    let mut hotel = Hotel::with_chaser();
    hotel.stand_and_aim_at((x, z), door);
    let away = chaser_at.offset_from(on_floor(x, z)).as_vec3();
    let chaser = hotel.named("Chaser");
    hotel.teleport(chaser, chaser_at, rotation_facing(away));
    hotel.ticks(1);
    assert_eq!(hotel.chaser_state(), ChaserState::Patrol);
    hotel.tap_interact();
    hotel.ticks(3);
    hotel.chaser_state() == ChaserState::Search
}

#[test]
fn it_hears_a_door_used_as_far_to_both_sides_but_not_through_a_wall() {
    for (door, x) in [("OfficeDoor", -9.0), ("SecurityRoomDoor", 9.0)] {
        let at_door = (x, -4.9);
        let hears_from = |x, z| hears_door(door, at_door, on_floor(x, z));
        for along_m in [-3.5, 3.5] {
            assert!(hears_from(x + along_m, -5.0), "{door} {along_m}");
        }
        assert!(!hears_from(x - 5.0, -5.0), "{door}");
        assert!(!hears_from(x, -2.3), "{door}");
    }
}

const WARDROBE_X: f64 = 15.0;
const INSIDE_WARDROBE: WorldPosition = WorldPosition::new(WARDROBE_X, 0.0, 9.4);
const WARDROBE_DOOR: &str = "Wardrobe102Door";

#[test]
fn it_opens_the_wardrobe_in_which_it_saw_the_player_hide() {
    let mut hotel = Hotel::with_chaser();
    hotel.move_character(on_floor(WARDROBE_X, 7.8));
    hotel.ticks(2);
    hotel.open_door(WARDROBE_DOOR);
    hotel.move_character(INSIDE_WARDROBE);
    let toward_wardrobe = Quat::from_axis_angle(Vec3::Y, std::f32::consts::PI);
    let chaser = hotel.named("Chaser");
    hotel.teleport(chaser, on_floor(17.0, 6.6), toward_wardrobe);
    let spot = hotel.named("Wardrobe102Inside");
    let remembers = |hotel: &Hotel| {
        let seen_by = hotel.get::<HidingSpot>(spot).seen_inside_by;
        hotel.world.entities().resolve(&seen_by) == Some(hotel.chaser_mind())
    };
    for _ in 0..10 {
        if !remembers(&hotel) {
            hotel.ticks(1);
        }
    }
    assert!(remembers(&hotel));
    assert_eq!(hotel.chaser_state(), ChaserState::Chase);

    hotel.shut_door(WARDROBE_DOOR);
    let mut reopened = false;
    for _ in 0..20 * SEC {
        hotel.ticks(1);
        reopened |= hotel.door(WARDROBE_DOOR).open;
        if hotel.is_in(HorrorState::Caught) {
            assert!(reopened, "caught through the shut door");
            return;
        }
    }
    panic!("the chaser stands at {:?}", hotel.chaser_place());
}

#[test]
fn it_searches_right_outside_the_wardrobe_when_it_did_not_see_the_player_hide() {
    let mut hotel = Hotel::with_chaser();
    hotel.move_character(INSIDE_WARDROBE);
    let chaser = hotel.named("Chaser");
    hotel.teleport(chaser, on_floor(WARDROBE_X, 6.6), Quat::IDENTITY);
    hotel.world.send_request(NoiseRequest {
        position: WorldPosition::new(WARDROBE_X, 1.0, 8.9),
        range_m: 6.0,
        ..NoiseRequest::default()
    });
    hotel.until_chaser_is_in(ChaserState::Search, 5);
    let mut nearest_m = f64::MAX;
    for _ in 0..16 * SEC {
        if hotel.chaser_state() != ChaserState::Search {
            break;
        }
        hotel.ticks(1);
        nearest_m = nearest_m.min(hotel.chaser_place().distance_to(INSIDE_WARDROBE));
        assert!(!hotel.door(WARDROBE_DOOR).open && hotel.is_in(HorrorState::Playing));
    }
    assert!(nearest_m < 2.0, "{nearest_m}");
    assert_eq!(hotel.chaser_state(), ChaserState::Patrol);
}

#[test]
fn it_follows_the_player_through_a_door_and_loses_them_in_a_wardrobe() {
    const ROOM_DOOR: &str = "LinenRoomDoor";
    const WARDROBE: &str = "WardrobeLinenDoor";
    const IN_ROOM_Z: f64 = 2.4;
    const CORRIDOR_Z: f64 = 5.0;
    let mut hotel = Hotel::with_chaser();
    for (x, z, door) in [(10.0, -1.8, WARDROBE), (8.0, IN_ROOM_Z, ROOM_DOOR)] {
        hotel.move_character(on_floor(x, z));
        hotel.ticks(2);
        hotel.open_door(door);
    }
    hotel.move_character(on_floor(5.0, 0.0));
    hotel.ticks(2);
    let is_approaching = |hotel: &Hotel| {
        let at = hotel.chaser_place();
        at.z > 3.0 && (-3.0..-1.0).contains(&at.x)
    };
    for _ in 0..12 * SEC {
        if !is_approaching(&hotel) {
            hotel.ticks(10);
            assert_eq!(hotel.chaser_state(), ChaserState::Patrol);
        }
    }
    assert!(is_approaching(&hotel), "{:?}", hotel.chaser_place());

    hotel.run_to(8.0, IN_ROOM_Z);
    hotel.run_to(8.0, CORRIDOR_Z);
    hotel.until_chaser_is_in(ChaserState::Chase, 30);
    hotel.run_to(8.0, IN_ROOM_Z);
    hotel.shut_door(ROOM_DOOR);
    hotel.run_to(10.0, -1.8);
    hotel.run_to(10.0, -3.4);
    hotel.shut_door(WARDROBE);

    let (mut came_in, mut searched) = (false, false);
    for _ in 0..40 * SEC {
        hotel.ticks(1);
        assert!(hotel.is_in(HorrorState::Playing) && !hotel.door(WARDROBE).open);
        came_in |= hotel.chaser_place().z < IN_ROOM_Z;
        searched |= hotel.chaser_state() == ChaserState::Search;
        if searched && hotel.chaser_state() == ChaserState::Patrol {
            break;
        }
    }
    assert!(hotel.door(ROOM_DOOR).open && came_in && searched);
    assert_eq!(hotel.chaser_state(), ChaserState::Patrol);
    for _ in 0..20 * SEC {
        if hotel.chaser_place().z <= CORRIDOR_Z - 0.5 {
            hotel.ticks(1);
        }
    }
    assert!(hotel.chaser_place().z > CORRIDOR_Z - 0.5);
    assert!(hotel.is_in(HorrorState::Playing));
}

type ChaserFrame = (
    WorldPosition,
    Quat,
    Option<StringId>,
    f32,
    f32,
    WorldPosition,
);

fn record_chaser() -> Vec<ChaserFrame> {
    let mut hotel = Hotel::with_chaser();
    let mut frames = Vec::new();
    for tick in 0..1000 {
        match tick {
            0 | 330 => hotel.move_character(AT_START),
            300 => hotel.move_character(on_floor(5.0, -5.0)),
            _ => {}
        }
        hotel.ticks(1);
        let place = hotel.get::<Transform>(hotel.named("Chaser"));
        let mind = hotel.chaser_mind();
        let behavior = hotel.get::<BehaviorRuntime>(mind);
        let last_known = hotel.get::<Chaser>(mind).last_known_position;
        frames.push((
            place.position,
            place.rotation,
            behavior.state,
            behavior.state_sec,
            behavior.since_seen_sec,
            last_known,
        ));
    }
    frames
}

#[test]
fn it_repeats_1000_ticks_exactly_on_any_number_of_threads() {
    let first = record_chaser();
    for state in ["patrol", "chase", "search"] {
        assert!(
            first.iter().any(|frame| frame.2 == StringId::named(state)),
            "{state}"
        );
    }
    for threads in [4, 1] {
        let pool = rayon::ThreadPoolBuilder::new().num_threads(threads).build();
        let again = pool.unwrap().install(record_chaser);
        let differing = first.iter().zip(&again).position(|(a, b)| a != b);
        assert_eq!(differing, None, "{threads} threads");
    }
}

#[test]
fn a_key_taken_with_the_chaser_at_hand_does_not_load_into_the_same_catch() {
    // Within its reach the round ends in the tick in which the key is taken, just outside it soon after.
    for chaser_away_m in [1.1, 1.6] {
        let mut hotel = Hotel::with_chaser();
        let chaser_start = hotel.position(hotel.named("ChaserStart"));
        let character = hotel.character();
        let player = hotel.position(character);
        let key = hotel.world.spawn("SecondKey");
        let place = Transform {
            position: player.translated(Vec3::new(0.0, 1.0, 0.5)),
            ..Transform::default()
        };
        hotel.world.insert(key, place);
        let pickup = KeyPickup {
            key: StringId::new("access_card"),
            ..KeyPickup::default()
        };
        hotel.world.insert(key, pickup);
        let take = InteractionActionItem {
            action: StringId::new("take"),
            prompt: "prompt.take_access_card".to_owned(),
            ..InteractionActionItem::default()
        };
        let interactable = Interactable {
            actions: vec![take],
            ..Interactable::default()
        };
        hotel.world.insert(key, interactable);
        hotel.ticks(1);
        let behind = player.translated(Vec3::new(0.0, 0.0, -chaser_away_m));
        let chaser = hotel.named("Chaser");
        hotel.teleport(chaser, behind, rotation_facing(Vec3::Z));
        let entities = hotel.world.entities();
        let request = InteractRequest {
            interactor: entities.make_ref(character),
            target: entities.make_ref(key),
            action: Some(StringId::new("take")),
            ..InteractRequest::default()
        };
        hotel.world.send_request(request);
        hotel.ticks(1);
        assert!(!hotel.world.entities().is_alive(key));
        for _ in 0..4 * SEC {
            if !hotel.is_in(HorrorState::Caught) {
                hotel.ticks(1);
            }
        }
        assert!(hotel.is_in(HorrorState::Caught), "{chaser_away_m}");

        hotel.ticks(150);
        assert!(hotel.is_in(HorrorState::Playing));
        assert!(hotel.chaser_place().distance_to(chaser_start) < 3.0);
        hotel.ticks(2 * SEC);
        assert!(hotel.is_in(HorrorState::Playing));
    }
}
