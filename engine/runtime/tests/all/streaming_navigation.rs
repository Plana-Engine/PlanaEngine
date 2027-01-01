//! A courier who walks through a town 4 km long, of which only the part around the hero is in the world.

use plana_ai::navigation::components::{
    NavigationAgent, NavigationAgentRuntime, NavigationAgentStatus,
};
use plana_ai::navigation::navigation_state::NavigationState;
use plana_anim::runtime::{AnimatorRuntime, SkinnedMeshRuntime};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_physics::character::{CharacterMoveInput, CharacterMovement, CharacterMovementRuntime};
use plana_physics::components::RigidBody;
use plana_physics::physics_world::PhysicsWorld;
use plana_runtime::config::InputRecording;
use plana_world::components::{GlobalOutOfSight, Transform};
use plana_world::entity::EntityId;

use crate::arena::{ARENA, Courier, Disk, Hero, Play, TICK_SEC};
use crate::interpolation::add_walker;
use crate::streaming::{OTHER, ROWS, at, entity, find, mind_of, uuid, write_town};

const SPEED_MPS: f64 = 12.0;

/// The courier starts beside the hero and has to go `distance_m` through the town.
fn play_errand(distance_m: f64) -> Play {
    play_errand_between((0.0, 20.0), (0.0, -distance_m), Vec::new())
}

/// Between places on the ground.
fn play_errand_between(from: (f64, f64), to: (f64, f64), mut others: Vec<Json>) -> Play {
    let courier = json_object! {
        "Transform": at(from.0, 0.9, from.1),
        "Mesh": json_object! { "mesh_asset_path": "engine://primitives/capsule" },
        "CharacterMovement": Json::object(),
        "CharacterMoveInput": Json::object(),
        "NavigationAgent": Json::object(),
        "Courier": json_object! {
            "to_m": Json::from(vec![Json::from(to.0), Json::from(0.0), Json::from(to.1)]),
            "speed_mps": SPEED_MPS,
        },
    };
    others.extend([
        entity(uuid(OTHER, 1), "Courier", courier),
        entity(
            uuid(OTHER, 2),
            "Ways",
            json_object! { "NavigationSurface": Json::object() },
        ),
    ]);
    let disk = Disk::new();
    write_town(&disk, ROWS, others);
    let mut play = Play::on(disk, |config| {
        config.input_recording = InputRecording::InputAndKeyframes;
    });
    play.set_speed(SPEED_MPS);
    play
}

fn courier(play: &Play) -> (WorldPosition, &NavigationAgentRuntime) {
    let couriers = play
        .world
        .query::<(EntityId, &Transform, &NavigationAgentRuntime, &Courier)>();
    let (entity, place, ..) = couriers.iter().next().expect("the courier is in the world");
    (place.position, play.world.expect(entity))
}

fn run(play: &mut Play, forwards: f32, meters: f64) {
    for _ in 0..(meters / SPEED_MPS / TICK_SEC) as u64 {
        play.input(0.0, forwards);
        play.frames(1);
    }
}

#[test]
fn a_courier_walks_on_through_cells_that_were_not_there_when_they_set_out() {
    let mut play = play_errand(600.0);
    play.frames(1);
    assert!(play.world.entities().parked_count() > 1000);
    let mesh_size = |play: &Play| {
        let navigation = play.world.resource::<NavigationState>().unwrap();
        navigation.mesh().unwrap().tile_count()
    };
    let at_start = mesh_size(&play);
    let mut passed_m = Vec::new();
    for _ in 0..13 {
        run(&mut play, 1.0, 50.0);
        let (position, agent) = courier(&play);
        assert_ne!(agent.status, NavigationAgentStatus::Unreachable);
        passed_m.push(-position.z);
    }
    let (position, agent) = courier(&play);
    assert_eq!(agent.status, NavigationAgentStatus::Arrived, "{passed_m:?}");
    // At this speed it takes meters to stop.
    assert!((position.z + 600.0).abs() < 4.0, "{passed_m:?}");
    // What is behind the hero went with its cells.
    assert!(mesh_size(&play) < at_start * 5 / 2);
}

#[test]
fn someone_far_away_walks_on_around_a_wall_that_is_out_of_the_world() {
    let wall = uuid(OTHER, 3);
    let half = Json::from([0.5, 2.0, 14.0].map(Json::from).to_vec());
    let components = json_object! {
        "Transform": at(-12.0, 2.0, -400.0), "Collider": json_object! { "half_extents_m": half },
    };
    let others = vec![entity(wall, "Wall", components)];
    // The hero stands still, at 0 m.
    let mut play = play_errand_between((40.0, -400.0), (-50.0, -400.0), others);
    play.frames(3);
    assert!(play.world.entities().is_parked(wall));
    let (_, agent) = courier(&play);
    let goes_around = |corner: &WorldPosition| (corner.z + 400.0).abs() > 14.0;
    assert!(agent.corners.iter().any(goes_around), "{:?}", agent.corners);

    let mut heights_m = Vec::new();
    for _ in 0..12 {
        play.frames(60);
        heights_m.push(courier(&play).0.y);
    }
    let (position, agent) = courier(&play);
    assert_eq!(agent.status, NavigationAgentStatus::Arrived, "{position:?}");
    let stays_on_ground = |height: &f64| height.abs() < 0.5;
    assert!(heights_m.iter().all(stays_on_ground), "{heights_m:?}");

    let recording = play.build_replay().unwrap();
    play.start_replay(&recording, Some(0.0)).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
}

#[test]
fn someone_far_away_knows_that_there_is_no_way_into_a_closed_yard() {
    let wall = |index: usize, x: f64, z: f64, half: [f64; 3]| {
        let half = Json::from(half.map(Json::from).to_vec());
        let components = json_object! {
            "Transform": at(x, 2.0, z), "Collider": json_object! { "half_extents_m": half },
        };
        entity(uuid(OTHER, 3 + index), &format!("Wall {index}"), components)
    };
    let walls = vec![
        wall(0, -4.0, -930.0, [0.5, 2.0, 4.5]),
        wall(1, 4.0, -930.0, [0.5, 2.0, 4.5]),
        wall(2, 0.0, -934.0, [4.5, 2.0, 0.5]),
        wall(3, 0.0, -926.0, [4.5, 2.0, 0.5]),
    ];
    let mut play = play_errand_between((0.0, -900.0), (0.0, -930.0), walls);
    play.frames(300);
    let (position, agent) = courier(&play);
    assert_eq!(agent.status, NavigationAgentStatus::Unreachable);
    assert!((position.z + 900.0).abs() < 0.1, "{position:?}");
    // Otherwise it looks for its way again in every tick.
    assert!(agent.follows_ground);
}

#[test]
fn someone_whom_nobody_is_near_to_walks_a_long_way_through_the_town() {
    // The hero stands still, at 0 m.
    let mut play = play_errand_between(
        (0.0, -1500.0),
        (0.0, -1900.0),
        vec![mind_of(uuid(OTHER, 1))],
    );
    let mut passed_m = Vec::new();
    for _ in 0..45 {
        play.frames(60);
        let (position, agent) = courier(&play);
        assert_ne!(agent.status, NavigationAgentStatus::Unreachable);
        passed_m.push(-position.z);
    }
    let (_, agent) = courier(&play);
    assert_eq!(agent.status, NavigationAgentStatus::Arrived, "{passed_m:?}");
    assert!(play.world.entities().parked_count() > 1000);
}

#[test]
fn who_is_too_far_to_see_holds_nothing_in_the_world_and_comes_back_onto_the_ground() {
    let mut play = play_errand_between((0.0, -900.0), (0.0, -200.0), Vec::new());
    let is_out_of_sight = |play: &Play| {
        let entity = find(play, uuid(OTHER, 1)).expect("the courier is in the world");
        play.world.has::<GlobalOutOfSight>(entity)
    };
    let near_courier = |play: &Play| {
        let courier = courier(play).0;
        let bodies = play.world.query::<(&RigidBody, &Transform)>();
        let near = |place: &Transform| place.position.distance_to(courier) < 40.0;
        bodies.iter().filter(|(_, place)| near(place)).count()
    };
    play.frames(120);
    assert!(is_out_of_sight(&play));
    assert_eq!(near_courier(&play), 0);
    let set_out_z = courier(&play).0.z;
    play.frames(60);
    let passed_m = courier(&play).0.z - set_out_z;
    assert!((passed_m - SPEED_MPS).abs() < 0.5, "{passed_m}");

    let hash = play.simulation_state_hash();
    let length_sec = play.rewind_position().length_sec;
    for time_sec in [length_sec * 0.4, length_sec] {
        play.rewind(time_sec);
    }
    assert_eq!(play.simulation_state_hash(), hash);

    play.set_paused(false);
    let mut stood = 0;
    for _ in 0..60 * 65 {
        play.frames(1);
        if is_out_of_sight(&play) {
            continue;
        }
        let entity = find(&play, uuid(OTHER, 1)).unwrap();
        let runtime = play.world.expect::<CharacterMovementRuntime>(entity);
        assert!(runtime.is_grounded, "{:?}", courier(&play).0);
        let height_m = play.world.expect::<Transform>(entity).position.y;
        assert!(height_m.abs() < 0.1, "{height_m}");
        stood += 1;
    }
    assert!(stood > 300, "{stood}");
    let (position, agent) = courier(&play);
    assert_eq!(agent.status, NavigationAgentStatus::Arrived, "{position:?}");
}

#[test]
fn who_is_too_far_to_see_holds_no_pose_until_somebody_comes_near() {
    let mut play = play_errand_between((0.0, 20.0), (0.0, 0.0), Vec::new());
    // The hero joins.
    play.frames(2);
    let walker = add_walker(&mut play);
    let entity = walker.entity;
    play.world.insert(entity, CharacterMovement::default());
    play.world.insert(entity, NavigationAgent::default());
    play.world.insert(entity, CharacterMoveInput::default());
    for (hero_z, is_near) in [(0.0, true), (-900.0, false), (0.0, true)] {
        let heroes = play.world.query::<(EntityId, &Hero)>();
        let hero = heroes.iter().next().expect("the hero is in the world").0;
        play.world.insert(hero, Transform::at(0.0, 0.0, hero_z));
        play.frames(90);
        assert_eq!(play.world.has::<GlobalOutOfSight>(entity), !is_near);
        let mesh = play.world.expect::<SkinnedMeshRuntime>(entity);
        assert_eq!(!mesh.model_matrices.is_empty(), is_near, "from {hero_z} m");
        let run = play.world.expect::<AnimatorRuntime>(entity);
        assert_eq!(!run.base_poses.is_empty(), is_near, "from {hero_z} m");
    }
}

#[test]
fn physics_goes_through_nobody_who_walked_near_and_is_too_far_to_see() {
    // Rounding turns whoever walks at an angle a little in every step, which Rapier takes for a motion.
    let mut play = play_errand_between((0.0, 20.0), (40.0, -300.0), Vec::new());
    // What is loose around the hero comes to rest.
    play.frames(150);
    let courier = find(&play, uuid(OTHER, 1)).expect("the courier is in the world");
    let count_active = |play: &Play| {
        let physics = play.world.resource::<PhysicsWorld>().unwrap();
        physics.active_body_count()
    };
    assert_eq!(count_active(&play), 1);
    let heroes = play.world.query::<(EntityId, &Hero)>();
    let hero = heroes.iter().next().expect("the hero is in the world").0;
    play.world.insert(hero, Transform::at(0.0, 0.0, -900.0));
    play.frames(300);
    assert!(play.world.has::<GlobalOutOfSight>(courier));
    assert_eq!(count_active(&play), 0);
}

#[test]
fn more_people_far_away_than_can_get_a_mesh_at_once_all_find_their_way() {
    const PEOPLE: usize = 150;
    let courier = |index: usize| {
        let (x, z) = (
            (index % 5) as f64 * 40.0 - 80.0,
            -500.0 - (index / 5) as f64 * 80.0,
        );
        let components = json_object! {
            "Transform": at(x, 0.0, z),
            "CharacterMovement": Json::object(),
            "CharacterMoveInput": Json::object(),
            "NavigationAgent": Json::object(),
            "Courier": json_object! {
                "to_m": Json::from([x, 0.0, z - 150.0].map(Json::from).to_vec()),
                "speed_mps": SPEED_MPS,
            },
        };
        entity(
            uuid(OTHER, 100 + index),
            &format!("Courier {index}"),
            components,
        )
    };
    let mut play = play_errand_between((0.0, 20.0), (0.0, 0.0), (0..PEOPLE).map(courier).collect());
    play.frames(60 * 50);
    let people = play
        .world
        .query::<(&NavigationAgentRuntime, &GlobalOutOfSight)>();
    let has_arrived =
        |agent: &NavigationAgentRuntime| agent.status == NavigationAgentStatus::Arrived;
    let arrived = people
        .iter()
        .filter(|(agent, _)| has_arrived(agent))
        .count();
    assert_eq!(arrived, PEOPLE);
}

#[test]
fn a_replay_of_an_errand_through_the_town_ends_the_same() {
    let mut play = play_errand(500.0);
    run(&mut play, 1.0, 420.0);
    let hash = play.simulation_state_hash();
    let recording = play.build_replay().unwrap();
    let length_sec = play.rewind_position().length_sec;
    for time_sec in [length_sec * 0.4, length_sec] {
        play.rewind(time_sec);
    }
    assert_eq!(play.simulation_state_hash(), hash);
    play.start_replay(&recording, Some(0.0)).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
    assert_eq!(play.simulation_state_hash(), hash);
}

#[test]
fn a_town_that_was_baked_ahead_is_only_read_and_plays_the_same() {
    let mut play = play_errand(500.0);
    let count_baked = |play: &Play| {
        let navigation = play.world.resource::<NavigationState>().unwrap();
        navigation.mesh().unwrap().rebuilt_tile_count()
    };
    run(&mut play, 1.0, 420.0);
    assert!(count_baked(&play) > 0);
    let recording = play.build_replay().unwrap();
    let (_, cooked) = play.bake_navigation().unwrap();
    assert!(
        cooked.baked > 0 && cooked.baked == cooked.tiles,
        "{cooked:?}"
    );
    let (_, again) = play.bake_navigation().unwrap();
    assert_eq!((again.baked, again.tiles), (0, cooked.tiles));

    play.start_replay(&recording, Some(0.0)).unwrap();
    play.watch();
    assert_eq!(play.matches_recording(), Some(true));
    assert_eq!(count_baked(&play), 0);

    play.load_scene(ARENA).unwrap();
    for _ in 0..8 {
        run(&mut play, 1.0, 50.0);
        assert_eq!(count_baked(&play), 0);
    }
}

#[test]
fn a_package_has_the_navigation_of_its_levels_and_none_of_levels_that_are_gone() {
    let surface = json_object! { "NavigationSurface": Json::object() };
    let half = Json::from([128.0, 0.5, 128.0].map(Json::from).to_vec());
    let ground = json_object! {
        "Transform": at(0.0, -0.5, 0.0), "Collider": json_object! { "half_extents_m": half },
    };
    let disk = Disk::new();
    write_town(
        &disk,
        0,
        vec![
            entity(uuid(OTHER, 2), "Ways", surface),
            entity(uuid(OTHER, 3), "Ground", ground),
        ],
    );
    let play = Play::on(disk, |_| {});
    let cooked = play.disk.folder.path().join("package");
    let folder = cooked.join("navigation");
    std::fs::create_dir_all(folder.join("0123456789abcdef")).unwrap();
    // Without a mesh there is no far view, so nothing asks for the cooker.
    let first = play.cook_levels("no cooker".as_ref(), &cooked).unwrap();
    assert_eq!(first.far_meshes, 0);
    assert!(first.navigation.baked > 100, "{first:?}");
    let levels = || std::fs::read_dir(&folder).unwrap().count();
    assert_eq!(levels(), 1);
    let again = play.cook_levels("no cooker".as_ref(), &cooked).unwrap();
    assert_eq!(again.navigation.baked, 0);
    assert_eq!(again.navigation.tiles, first.navigation.tiles);
}
