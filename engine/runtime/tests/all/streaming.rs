//! A strip of a town, 4 km long, that the hero runs through: near them it is in the world, and the rest is parked.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3};
use plana_core::uuid::Uuid;
use plana_gameplay::kinematic_mover::MoverMoveRequest;
use plana_physics::components::RigidBody;
use plana_runtime::config::InputRecording;
use plana_world::components::{Mesh, Name, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::scene::SCHEMA_VERSION;

use crate::arena::{Disk, Hero, Play, TICK_SEC, file, write};

pub const ROWS: usize = 60;
pub const COLUMNS: usize = 4;
pub const BLOCK_M: f64 = 64.0;
const PARTS: usize = 43;
/// Of all that stands in the town.
const ENTITIES: usize = ROWS * COLUMNS * (PARTS + 3);
pub const FAST_MPS: f64 = 70.0;

pub fn uuid(kind: u32, index: usize) -> Uuid {
    Uuid::parse(&format!("{kind:08x}-0000-4000-8000-{index:012x}")).unwrap()
}
const BLOCK: u32 = 1;
pub const CRATE: u32 = 2;
const SLAB: u32 = 3;
pub const OTHER: u32 = 4;

pub fn at(x: f64, y: f64, z: f64) -> Json {
    json_object! { "position": Json::from(vec![x, y, z].into_iter().map(Json::from).collect::<Vec<_>>()) }
}
pub fn entity(uuid: Uuid, name: &str, components: Json) -> Json {
    json_object! { "uuid": uuid.to_string(), "name": name, "components": components }
}
pub fn boxed() -> Json {
    json_object! { "mesh_asset_path": "engine://primitives/box" }
}

/// `rows`: how much of the town there is. `others` are added to it.
pub fn write_town(disk: &Disk, rows: usize, others: Vec<Json>) {
    let root = json_object! {
        "Transform": Json::object(), "Mesh": boxed(), "Collider": Json::object(),
    };
    let part = |index: usize| {
        let components = json_object! {
            "Transform": at((index % 7) as f64 * 3.0, 1.0, (index / 7) as f64 * 3.0),
            "ChildOf": json_object! { "parent": uuid(9, 0).to_string() },
            "Mesh": boxed(),
        };
        entity(uuid(9, index + 1), &format!("Part {index}"), components)
    };
    let mut parts = vec![entity(uuid(9, 0), "Block", root)];
    parts.extend((0..PARTS).map(part));
    write(&disk.game(), "prefabs/block.prefab.json", &file(5, parts));

    let mut entities = others;
    for index in 0..rows * COLUMNS {
        let x = ((index % COLUMNS) as f64 - 1.5) * BLOCK_M;
        let z = (index / COLUMNS) as f64 * -BLOCK_M;
        let add = |kind, name: &str, components| {
            entity(uuid(kind, index), &format!("{name} {index}"), components)
        };
        let prefab = json_object! { "path": "game://prefabs/block.prefab.json" };
        entities.push(add(
            BLOCK,
            "Block",
            json_object! { "Transform": at(x, 0.5, z), "Prefab": prefab },
        ));
        entities.push(add(
            CRATE,
            "Crate",
            json_object! {
                "Transform": at(x - 8.0, 3.0, z), "Mesh": boxed(), "Collider": Json::object(),
                "RigidBody": Json::object(),
            },
        ));
        let half = Json::from(vec![Json::from(32.0), Json::from(0.5), Json::from(32.0)]);
        entities.push(add(
            SLAB,
            "Slab",
            json_object! {
                "Transform": at(x, -0.5, z), "Collider": json_object! { "half_extents_m": half },
            },
        ));
    }
    entities.push(entity(
        uuid(OTHER, 0),
        "Start",
        json_object! { "Transform": at(0.0, 0.0, 0.0), "PlayerStart": Json::object() },
    ));
    let mut scene = file(SCHEMA_VERSION.into(), entities);
    scene.set("scene_name", "arena");
    write(&disk.game(), "scenes/arena.scene.json", &scene);
}

pub fn play_town(rows: usize, others: Vec<Json>) -> Play {
    let disk = Disk::new();
    write_town(&disk, rows, others);
    let mut play = Play::on(disk, |config| {
        config.input_recording = InputRecording::InputAndKeyframes;
    });
    play.set_speed(FAST_MPS);
    play
}

/// Forwards through the town, which is towards -z.
pub fn run(play: &mut Play, forwards: f32, frames: u64) {
    for _ in 0..frames {
        play.input(0.0, forwards);
        play.frames(1);
    }
}
pub fn frames_for(meters: f64) -> u64 {
    (meters / FAST_MPS / TICK_SEC) as u64
}
pub fn find(play: &Play, uuid: Uuid) -> Option<EntityId> {
    play.world.entities().find_by_uuid(uuid)
}
fn hero_z(play: &Play) -> f64 {
    let heroes = play.world.query::<(&Hero, &Transform)>();
    heroes.iter().next().unwrap().1.position.z
}
pub fn block_in_row(row: usize) -> Uuid {
    uuid(BLOCK, row * COLUMNS)
}

#[test]
fn only_what_is_near_the_player_is_in_the_world() {
    let mut play = play_town(ROWS, Vec::new());
    assert!(play.world.entities().count() >= ENTITIES);
    play.frames(1);
    let first = |play: &Play| find(play, block_in_row(0)).is_some();
    let last = |play: &Play| find(play, block_in_row(ROWS - 1)).is_some();
    assert!(first(&play) && !last(&play));
    assert!(play.world.entities().is_parked(block_in_row(ROWS - 1)));

    let mut most = 0;
    for _ in 0..frames_for(3700.0) {
        run(&mut play, 1.0, 1);
        most = most.max(play.world.entities().count());
        let near = (hero_z(&play) / -BLOCK_M).round() as usize;
        for row in near.saturating_sub(3)..(near + 4).min(ROWS) {
            assert!(
                find(&play, block_in_row(row)).is_some(),
                "row {row} at {near}"
            );
        }
    }
    assert!(!first(&play) && last(&play));
    assert!(
        most < ENTITIES / 4,
        "{most} entities were in the world at once"
    );
    play.with_whole_level(|play| {
        let blocks = play.world.query::<(&Name, &Mesh)>();
        let blocks = blocks
            .iter()
            .filter(|(name, _)| name.name.starts_with("Part"));
        assert_eq!(blocks.count(), ROWS * COLUMNS * PARTS);
    });
}

#[test]
fn a_level_twice_as_long_costs_no_more_to_run_through() {
    let count_visits = |rows: usize| {
        let mut play = play_town(rows, Vec::new());
        play.frames(1);
        let before = play.world.visited_entity_count();
        run(&mut play, 1.0, frames_for(1000.0));
        play.world.visited_entity_count() - before
    };
    let (short, long) = (count_visits(ROWS), count_visits(ROWS * 2));
    assert!(
        long <= short + short / 10,
        "{short} entities visited in the level, {long} in one twice as long"
    );
}

#[test]
fn whatever_can_fall_has_the_ground_under_it() {
    let mut play = play_town(ROWS, Vec::new());
    run(&mut play, 1.0, frames_for(3700.0));
    run(&mut play, -1.0, frames_for(3700.0));
    play.with_whole_level(|play| {
        let crates = play.world.query::<(&RigidBody, &Transform)>();
        assert_eq!(crates.iter().count(), ROWS * COLUMNS);
        for (_, place) in &crates {
            assert!(
                place.position.y > 0.4,
                "a crate fell to {:?}",
                place.position
            );
        }
    });
}

#[test]
fn a_replay_and_a_rewind_park_the_same() {
    let mut play = play_town(ROWS, Vec::new());
    run(&mut play, 1.0, frames_for(1500.0));
    run(&mut play, -1.0, frames_for(700.0));
    let hash = play.simulation_state_hash();
    let in_world = play.world.entities().count();
    let recording = play.build_replay().unwrap();
    assert!(recording["unreplayable_changes"].is_empty());

    let length_sec = play.rewind_position().length_sec;
    for time_sec in [length_sec * 0.4, length_sec] {
        play.rewind(time_sec);
    }
    assert_eq!(play.simulation_state_hash(), hash);
    assert_eq!(play.world.entities().count(), in_world);

    play.start_replay(&recording, Some(0.0)).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
    assert_eq!(play.simulation_state_hash(), hash);
}

#[test]
fn what_the_game_changed_is_still_so_when_the_player_comes_back() {
    let mut play = play_town(ROWS, Vec::new());
    play.frames(5);
    let (moved, gone) = (uuid(BLOCK, 1), uuid(BLOCK, 2));
    let entity = find(&play, moved).unwrap();
    let mut place = play.world.get_mut::<Transform>(entity).unwrap();
    place.edit(|place| place.position.y = 7.0);
    let destroyed = find(&play, gone).unwrap();
    play.world.despawn(destroyed);

    run(&mut play, 1.0, frames_for(900.0));
    assert!(play.world.entities().is_parked(moved));
    assert!(play.world.get::<Transform>(entity).is_none());
    run(&mut play, -1.0, frames_for(900.0));
    assert_eq!(find(&play, moved), Some(entity));
    assert_eq!(play.world.expect::<Transform>(entity).position.y, 7.0);
    let entities = play.world.entities();
    assert!(find(&play, gone).is_none() && !entities.is_parked(gone));
}

#[test]
fn what_the_game_carried_along_stays_with_the_player() {
    let mut play = play_town(ROWS, Vec::new());
    play.frames(5);
    let carried = uuid(BLOCK, 1);
    let entity = find(&play, carried).unwrap();
    for _ in 0..frames_for(900.0) {
        run(&mut play, 1.0, 1);
        let z = hero_z(&play);
        let mut place = play.world.get_mut::<Transform>(entity).unwrap();
        place.edit(|place| place.position.z = z);
    }
    assert!(play.world.entities().is_parked(uuid(BLOCK, 2)));
    assert_eq!(find(&play, carried), Some(entity));
    // Left behind, it is parked where it was left.
    run(&mut play, 1.0, frames_for(400.0));
    assert!(play.world.entities().is_parked(carried));
    run(&mut play, -1.0, frames_for(300.0));
    assert_eq!(find(&play, carried), Some(entity));
}

#[test]
fn what_another_thing_names_and_what_has_no_place_stay() {
    let far = |x: f64| at(x, 0.0, -3000.0);
    let gate = uuid(OTHER, 1);
    let others = vec![
        entity(
            gate,
            "Gate",
            json_object! { "Transform": far(1.0), "Mesh": boxed() },
        ),
        entity(
            uuid(OTHER, 2),
            "Opener",
            json_object! {
                "Transform": far(2.0), "Mesh": boxed(),
                "SequencePlayer": json_object! {
                    "bindings": json_object! { "Gate": gate.to_string() },
                },
            },
        ),
        entity(
            uuid(OTHER, 3),
            "Rules",
            json_object! { "Transform": far(3.0) },
        ),
        entity(
            uuid(OTHER, 4),
            "Fence",
            json_object! { "Transform": far(4.0), "Mesh": boxed() },
        ),
    ];
    let mut play = play_town(ROWS, others);
    play.frames(3);
    for index in 1..4 {
        assert!(find(&play, uuid(OTHER, index)).is_some(), "{index}");
    }
    assert!(play.world.entities().is_parked(uuid(OTHER, 4)));
}

#[test]
fn a_save_holds_what_is_parked() {
    let kept = uuid(OTHER, 1);
    let chest = json_object! {
        "Transform": at(0.0, 0.0, -2000.0), "Mesh": boxed(), "Saved": Json::object(),
    };
    let mut play = play_town(ROWS, vec![entity(kept, "Chest", chest)]);
    play.frames(5);
    assert!(play.world.entities().is_parked(kept));
    let slot = plana_core::string_id::StringId::new("one");
    play.world
        .send_request(plana_gameplay::save_game::SaveGameRequest { slot });
    play.frames(2);
    assert!(play.world.entities().is_parked(kept));
    let save = std::fs::read_to_string(play.disk.folder.path().join("save/one.save.json")).unwrap();
    assert!(save.contains(&kept.to_string()));
    play.world
        .send_request(plana_gameplay::save_game::LoadGameRequest { slot });
    play.frames(5);
    assert!(play.world.entities().is_parked(kept));
}

#[test]
fn a_new_build_of_the_game_takes_the_whole_level_over() {
    let mut play = play_town(ROWS, Vec::new());
    run(&mut play, 1.0, 60);
    let parked = play.world.entities().parked_count();
    let restart = play.fast_restart_to_json().unwrap();
    assert_eq!(play.world.entities().parked_count(), parked);
    assert!(restart["entities"].elements().len() >= ENTITIES);
}

#[test]
fn the_lights_of_what_is_parked_shine_on_until_they_are_far_for_their_range() {
    let lamp = |index: usize, z: f64, range_m: f64| {
        let light = json_object! { "range_m": range_m };
        let components = json_object! { "Transform": at(40.0, 6.0, z), "PointLight": light };
        entity(uuid(OTHER, index), &format!("Lamp {index}"), components)
    };
    let lamps = vec![
        lamp(1, -20.0, 10.0),
        lamp(2, -400.0, 10.0),
        lamp(3, -600.0, 10.0),
        lamp(4, -1500.0, 10.0),
        lamp(5, -1500.0, 40.0),
    ];
    let mut play = play_town(ROWS, lamps);
    play.frames(1);
    let scene = play.picture_scene().unwrap();
    let [near] = &scene.local_lights[..] else {
        panic!("{:?}", scene.local_lights);
    };
    let lights = scene.far_lights.iter();
    let mut far: Vec<_> = lights
        .map(|light| (light.position.z, light.intensity / near.intensity))
        .collect();
    far.sort_by(|a, b| b.0.total_cmp(&a.0));
    let [whole, fading, strong] = far[..] else {
        panic!("{far:?}");
    };
    assert_eq!((whole, strong), ((-400.0, 1.0), (-1500.0, 1.0)));
    assert!(
        fading.0 == -600.0 && (0.1..0.9).contains(&fading.1),
        "{fading:?}"
    );
}

#[test]
fn what_moves_stays_until_it_is_too_small_to_see() {
    let mover = |index: usize, x: f64, z: f64, half_m: f64| {
        let half = Json::from([half_m; 3].map(Json::from).to_vec());
        let light = json_object! { "range_m": 50.0 };
        let components = json_object! {
            "Transform": at(x, half_m, z), "RigidBody": Json::object(), "PointLight": light,
            "Collider": json_object! { "half_extents_m": half },
        };
        entity(uuid(OTHER, index), &format!("Mover {index}"), components)
    };
    let (large, small) = (uuid(OTHER, 1), uuid(OTHER, 2));
    let mut play = play_town(
        ROWS,
        vec![mover(1, 0.0, -700.0, 2.0), mover(2, 16.0, -300.0, 0.2)],
    );
    play.frames(60);
    assert!(play.world.entities().is_parked(small));
    let entity = find(&play, large).expect("it is more than 5 pixels high");
    let height_m = play.world.expect::<Transform>(entity).position.y;
    assert!(
        (height_m - 2.0).abs() < 0.05,
        "the ground under it is there: {height_m}"
    );
    run(&mut play, 1.0, frames_for(700.0));
    assert!(find(&play, large).is_some() && find(&play, small).is_none());
    run(&mut play, 1.0, frames_for(1000.0));
    assert!(play.world.entities().is_parked(large));
}

/// A lift, which the engine moves for as long as it takes.
fn lift(place: Json, move_sec: f64) -> Json {
    json_object! {
        "Transform": place, "Mesh": boxed(),
        "RigidBody": json_object! { "motion_kind": "Kinematic" }, "Collider": Json::object(),
        "KinematicMover": json_object! { "move_duration_sec": move_sec },
    }
}

#[test]
fn what_moves_far_away_goes_on_and_is_parked_once_it_rests() {
    let far = uuid(OTHER, 1);
    let mut play = play_town(
        ROWS,
        vec![entity(far, "Lift", lift(at(40.0, 5.0, -3000.0), 20.0))],
    );
    play.frames(5);
    let entity = find(&play, far).expect("it may set out");
    play.world.send_request(MoverMoveRequest {
        mover: EntityRef::to(far),
        offset_m: Vec3::Y * 20.0,
        rotation_offset: Quat::IDENTITY,
    });
    play.frames(60 * 21);
    let height_m = play.world.expect::<Transform>(entity).position.y;
    assert!((height_m - 25.0).abs() < 0.01, "{height_m}");
    play.frames(60 * 31);
    assert!(play.world.entities().is_parked(far));
}

/// Whoever it steers stays in the world.
pub fn mind_of(body: Uuid) -> Json {
    let mind = json_object! { "controlled": body.to_string() };
    entity(
        uuid(OTHER, 99),
        "Mind",
        json_object! { "AiController": mind },
    )
}

#[test]
fn who_walks_far_away_meets_what_lies_in_the_way() {
    let walker = json_object! {
        "Transform": at(-36.0, 0.9, -3004.0), "Mesh": boxed(), "CharacterMovement": Json::object(),
    };
    let others = vec![
        entity(uuid(OTHER, 1), "Walker", walker),
        mind_of(uuid(OTHER, 1)),
    ];
    let mut play = play_town(ROWS, others);
    play.frames(120);
    // It stands beside a crate that nobody is near to.
    let place = |play: &Play, id| {
        let entity = find(play, id).expect("it is in the world");
        play.world.expect::<Transform>(entity).position
    };
    let walker = place(&play, uuid(OTHER, 1));
    assert!(walker.y > -0.5, "the ground is there: {walker:?}");
    let crates = play.world.query::<(&RigidBody, &Transform)>();
    let is_beside = |place: &Transform| place.position.distance_to(walker) < 40.0;
    assert!(crates.iter().any(|(_, place)| is_beside(place)));
    let far = |place: &Transform| (-2900.0..-400.0).contains(&place.position.z);
    assert!(
        !crates.iter().any(|(_, place)| far(place)),
        "the others rest"
    );
}
