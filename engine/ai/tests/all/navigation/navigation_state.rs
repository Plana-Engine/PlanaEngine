use plana_ai::navigation::navigation_mesh::ObstacleBox;
use plana_ai::navigation::navigation_state::NavigationState;
use plana_core::math::{Vec3, WorldPosition};

use super::boxes;

const ORIGIN: WorldPosition = WorldPosition::new(0.0, 0.0, 0.0);
const ISLAND: ([f32; 3], [f32; 3]) = ([1.0, -0.2, 1.0], [6.0, 0.0, 6.0]);
const SECOND_ISLAND: ([f32; 3], [f32; 3]) = ([16.0, -0.2, 1.0], [21.0, 0.0, 6.0]);

#[test]
fn a_mesh_is_built_once_and_forgotten_on_reset() {
    let mut state = NavigationState::default();
    assert!(!state.is_built() && state.mesh().is_none());
    assert_eq!(state.mesh_version(), 0);
    state.build(ORIGIN, &[]);
    assert!(state.is_built() && state.mesh().is_none());
    state.reset();
    assert!(!state.is_built());
    state.build(ORIGIN, &boxes(&[ISLAND]));
    assert!(state.is_built() && state.mesh().is_some());
    let built_version = state.mesh_version();
    state.reset();
    assert!(state.mesh().is_none());
    assert!(state.mesh_version() > built_version);
}

#[test]
fn a_covered_tile_cannot_hide_the_removal_of_another_island() {
    let mut state = NavigationState::default();
    let both = boxes(&[ISLAND, SECOND_ISLAND]);
    state.build(ORIGIN, &both);
    assert_eq!(state.mesh().unwrap().tile_count(), 2);
    state.update_obstacles(vec![ObstacleBox {
        center: Vec3::new(3.5, 1.0, 3.5),
        half_extents: Vec3::new(3.0, 1.0, 3.0),
    }]);
    assert_eq!(state.mesh().unwrap().tile_count(), 1);
    let version = state.mesh_version();
    state.begin_rebuild(ORIGIN, || both);
    state.finish_rebuild();
    assert_eq!(state.mesh_version(), version);
    let removed = Vec3::new(18.0, 0.0, 3.5);
    assert!(state.mesh().unwrap().find_nearest_point(removed).is_some());
    state.begin_rebuild(ORIGIN, || boxes(&[ISLAND]));
    state.finish_rebuild();
    assert!(state.mesh_version() > version);
    assert!(state.mesh().unwrap().find_nearest_point(removed).is_none());
}

#[test]
fn the_same_tiles_at_a_new_origin_are_a_new_mesh_only_on_finish() {
    let mut state = NavigationState::default();
    let level = boxes(&[ISLAND]);
    state.build(ORIGIN, &level);
    let version = state.mesh_version();
    let new_origin = WorldPosition::new(500.0, 0.0, 200.0);
    state.begin_rebuild(new_origin, || level);
    assert_eq!(state.origin(), ORIGIN);
    assert_eq!(state.mesh_version(), version);
    state.finish_rebuild();
    assert!(state.mesh().is_some());
    assert_eq!(state.origin(), new_origin);
    assert!(state.mesh_version() > version);
}

#[test]
fn a_rebuild_that_leaves_nothing_walkable_takes_the_mesh_away() {
    let mut state = NavigationState::default();
    state.build(ORIGIN, &boxes(&[ISLAND]));
    let version = state.mesh_version();
    let wall = [[
        Vec3::ZERO,
        Vec3::new(4.0, 0.0, 0.0),
        Vec3::new(4.0, 3.0, 0.0),
    ]];
    state.begin_rebuild(ORIGIN, move || wall.to_vec());
    state.finish_rebuild();
    assert!(state.mesh().is_none());
    assert!(state.mesh_version() > version);
}

#[test]
fn a_copy_made_during_a_rebuild_finishes_it_the_same_way() {
    let mut played = NavigationState::default();
    played.build(ORIGIN, &boxes(&[ISLAND]));
    played.begin_rebuild(ORIGIN, || boxes(&[ISLAND, SECOND_ISLAND]));
    let mut saved = played.clone();
    played.finish_rebuild();
    saved.finish_rebuild();
    let mesh = played.mesh().unwrap();
    assert_eq!(mesh.tile_count(), 2);
    assert!(std::ptr::eq(saved.mesh().unwrap(), mesh));
    assert_eq!(saved.mesh_version(), played.mesh_version());
}

#[test]
fn a_copy_finds_the_same_ways_long_after_the_mesh_it_was_made_of_is_gone() {
    let mut played = NavigationState::default();
    played.build(ORIGIN, &boxes(&[ISLAND]));
    played.update_obstacles(vec![ObstacleBox {
        center: Vec3::new(3.0, 1.0, 3.0),
        half_extents: Vec3::new(0.5, 1.0, 0.5),
    }]);
    let way = |state: &NavigationState| {
        let mesh = state.mesh().unwrap();
        mesh.find_path(Vec3::new(1.5, 0.0, 1.5), Vec3::new(5.5, 0.0, 5.5))
    };
    let before = way(&played);
    assert!(before.len() > 2, "around the obstacle: {before:?}");
    let saved = played.clone();
    played.reset();
    assert_eq!(way(&saved), before);
}

#[test]
fn a_rebuild_can_finish_inside_the_only_worker() {
    let pool = rayon::ThreadPoolBuilder::new()
        .num_threads(1)
        .build()
        .unwrap();
    let (done, ready) = std::sync::mpsc::channel();
    pool.spawn(move || {
        let mut state = NavigationState::default();
        state.begin_rebuild(ORIGIN, || boxes(&[ISLAND]));
        state.finish_rebuild();
        let _ = done.send(state.mesh().is_some());
    });
    assert_eq!(
        ready.recv_timeout(std::time::Duration::from_secs(10)),
        Ok(true)
    );
}
