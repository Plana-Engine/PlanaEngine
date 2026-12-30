use plana_ai::navigation::components::{NavigationObstacle, NavigationRebuildRequest};
use plana_ai::navigation::navigation_mesh::{NavigationMesh, NavigationMeshConfig, Reuse};
use plana_ai::navigation::navigation_state::NavigationState;
use plana_asset::fracture::FractureMaterial;
use plana_core::asset_path::PrefabPath;
use plana_core::json::Json;
use plana_core::math::{Quat, Vec3};
use plana_physics::breakable::BrokenMessage;
use plana_physics::components::{BodyMotionKind, Collider, Sensor};
use plana_physics::queries::Physics;
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, TimePause};

use super::{Level, place};

fn quarter_turn() -> Quat {
    Quat::from_axis_angle(Vec3::new(0.0, 1.0, 0.0), std::f32::consts::FRAC_PI_2)
}

#[test]
fn an_asked_rebuild_is_there_on_the_next_tick_and_not_after_the_scene() {
    let mut level = Level::with_wall(3.0);
    level.tick();
    let version = level.navigation().mesh_version();
    level.spawn_box("Block", [0.0, 1.0, 4.5], [0.25, 1.0, 1.5]);
    let ask = |level: &mut Level| {
        level.world.send_request(NavigationRebuildRequest {});
    };
    ask(&mut level);
    ask(&mut level);
    level.tick();
    assert_eq!(level.navigation().mesh_version(), version);
    assert!(level.has_way_across());
    level.tick();
    assert_eq!(level.navigation().mesh_version(), version + 1);
    assert!(!level.has_way_across());
    let mesh = level.navigation().mesh().unwrap();
    assert_eq!(mesh.rebuilt_tile_count(), 2);

    ask(&mut level);
    level.tick();
    level.tick();
    assert_eq!(level.navigation().mesh_version(), version + 1);

    ask(&mut level);
    level.tick();
    level.world.clear();
    level.world.set_resource(NavigationState::default());
    level.add_floor_and_wall(3.0);
    for _ in 0..3 {
        level.tick();
    }
    assert!(level.has_way_across());
}

#[test]
fn a_request_can_come_as_json() {
    let mut level = Level::empty();
    (level.world)
        .send_request_json("NavigationRebuildRequest", &Json::object())
        .unwrap();
    let requests = level.world.take_requests::<NavigationRebuildRequest>();
    assert_eq!(requests.len(), 1);
}

#[test]
fn the_mesh_is_built_once_and_goes_with_its_surface() {
    let mut level = Level::with_wall(3.0);
    let door = level.spawn_box("Door", [3.0, 0.0, 0.0], [0.03, 1.0, 1.0]);
    level.set_motion(door, BodyMotionKind::Kinematic);
    level.tick();
    let built = level.navigation().mesh_version();

    level.edit_transform(door, |door| door.rotation = quarter_turn());
    level.spawn_box("Crate", [-3.0, 0.5, 3.0], [0.5; 3]);
    for _ in 0..5 {
        level.tick();
    }
    assert_eq!(level.navigation().mesh_version(), built);

    level.world.clear();
    level.tick();
    assert!(level.navigation().mesh().is_none());
    level.add_floor_and_wall(3.0);
    level.tick();
    assert!(level.navigation().mesh().is_some());
    assert!(level.navigation().mesh_version() > built);
}

#[test]
fn the_mesh_is_also_built_and_rebuilt_while_the_game_is_paused() {
    let mut level = Level::with_wall(3.0);
    level.world.set_resource(FixedTime {
        pause: TimePause::ByTools,
        ..FixedTime::default()
    });
    level.tick();
    assert!(level.way_across().len() > 2);
    let wall = level.world.find_by_name("Wall").unwrap();
    level.world.despawn(wall);
    level.world.send_request(NavigationRebuildRequest {});
    level.tick();
    level.tick();
    assert_eq!(level.way_across().len(), 2);
}

#[test]
fn a_hole_in_a_wall_is_a_way_through() {
    let mut level = Level::with_wall(6.0);
    level.world.register_message::<BrokenMessage>();
    level.tick();
    assert!(!level.has_way_across());
    let wall = level.world.find_by_name("Wall").unwrap();
    let broken = |had_fallen| BrokenMessage {
        entity: level.world.entities().make_ref(wall),
        positions: vec![place([0.0, 1.0, 0.0])],
        had_fallen,
        standing_count: 0,
        material: FractureMaterial::Stone,
        dust: PrefabPath::default(),
    };
    let (hit, rubble) = (broken(false), broken(true));
    level.world.despawn(wall);
    for (message, is_open) in [(rubble, false), (hit, true)] {
        level.world.clear_messages();
        level.world.write_message(message);
        level
            .systems
            .run_stage(SystemStage::PostPhysics, &mut level.world)
            .unwrap();
        for _ in 0..3 {
            level.tick();
        }
        assert_eq!(level.has_way_across(), is_open);
    }
}

#[test]
fn an_obstacle_changes_routes_only_when_it_moves() {
    let mut level = Level::with_wall(3.0);
    let obstacle = level.spawn("Obstacle", [0.0, 1.0, 4.5]);
    let size = NavigationObstacle {
        half_extents_m: Vec3::new(0.25, 1.0, 1.6),
    };
    level.world.insert(obstacle, size);
    level.tick();
    assert!(!level.has_way_across());
    let version = level.navigation().mesh_version();
    level.tick();
    level.tick();
    assert_eq!(level.navigation().mesh_version(), version);

    level.put(obstacle, [20.0, 1.0, 4.5]);
    level.tick();
    assert_eq!(level.navigation().mesh_version(), version + 1);
    assert!(level.has_way_across());
}

fn triangle_count(level: &Level) -> usize {
    let physics = Physics::of(&level.world).unwrap();
    physics.collect_standing_shapes(None).triangles().len()
}

#[test]
fn only_what_stands_still_and_blocks_shapes_the_mesh() {
    const BOX_TRIANGLES: usize = 12;
    let mut level = Level::empty();
    level.spawn_box("Floor", [0.0, -0.1, 0.0], [5.0, 0.1, 5.0]);
    let wall = level.spawn_box("Wall", [0.0, 0.0, -1.0], [0.25, 1.0, 4.0]);
    let wall = level.world.get_mut::<Collider>(wall).unwrap();
    wall.local_offset_m = Vec3::new(0.0, 1.0, 0.0);
    let ramp = level.spawn_box("Ramp", [-4.0, 0.2, -4.0], [0.5; 3]);
    level.edit_transform(ramp, |ramp| {
        ramp.rotation = Quat::from_xyzw(0.121_869_34, 0.0, 0.0, 0.992_546_15);
        ramp.scale = Vec3::new(0.46, 0.2, 0.58);
    });
    let door = level.spawn_box("Door", [0.0, 1.0, 4.0], [0.25, 1.0, 1.0]);
    level.set_motion(door, BodyMotionKind::Kinematic);
    let crate_box = level.spawn_box("Crate", [-3.0, 0.5, 3.0], [0.5; 3]);
    level.set_motion(crate_box, BodyMotionKind::Dynamic);
    let zone = level.spawn_box("Zone", [3.0, 1.0, 3.0], [1.0; 3]);
    level.world.insert(zone, Sensor::default());
    level.tick();

    assert_eq!(triangle_count(&level), 3 * BOX_TRIANGLES);
    let physics = Physics::of(&level.world).unwrap();
    let shapes = physics.collect_standing_shapes(None);
    let triangles = shapes.triangles();
    assert_eq!(shapes.origin, place([0.0; 3]));
    for corner in triangles.as_flattened() {
        assert!(corner.x.abs() <= 5.001 && corner.z.abs() <= 5.001);
        assert!((-0.201..=2.001).contains(&corner.y));
    }
    let mesh = build(&triangles);
    let way = mesh.find_path(Vec3::new(-3.0, 0.0, -3.0), Vec3::new(3.0, 0.0, -3.0));
    assert!(way.iter().any(|corner| corner.z > 3.3));

    level.edit_transform(door, |door| door.rotation = quarter_turn());
    level.tick();
    level.tick();
    assert_eq!(triangle_count(&level), 3 * BOX_TRIANGLES);
}

fn build(triangles: &[[Vec3; 3]]) -> NavigationMesh {
    NavigationMesh::build(triangles, NavigationMeshConfig::default(), Reuse::Nothing).unwrap()
}

#[test]
fn a_level_far_from_the_world_origin_has_an_exact_mesh() {
    // A float steps by 0.5 m here, so floats in world space could not hold the 0.37 m.
    const CENTER: [f64; 3] = [5_000_000.37, -0.1, -3_000_000.37];
    let mut level = Level::empty();
    level.spawn_box("Floor", CENTER, [5.0, 0.1, 5.0]);
    level.tick();
    let physics = Physics::of(&level.world).unwrap();
    let shapes = physics.collect_standing_shapes(None);
    let triangles = shapes.triangles();
    let center = place(CENTER).offset_from(shapes.origin);
    let highest_x =
        (triangles.as_flattened().iter()).fold(f32::MIN, |highest, at| highest.max(at.x));
    assert!((f64::from(highest_x) - (center.x + 5.0)).abs() < 1e-3);
    let on_floor = |x| center.as_vec3() + Vec3::new(x, 0.1, 0.0);
    let way = build(&triangles).find_path(on_floor(-3.0), on_floor(3.0));
    assert_eq!(way.len(), 2);
}
