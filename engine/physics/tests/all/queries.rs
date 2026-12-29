use plana_core::asset_path::MeshPath;
use plana_core::math::{Quat, Vec3};
use plana_core::string_id::StringId;
use plana_physics::components::{
    BodyMotionKind, Collider, ColliderShapeKind, RigidBody, RigidBodyRuntime, Sensor,
};
use plana_physics::queries::{
    MotionMask, NavigationGeometry, PhysicsQueryFilter, ProbeShape, Raycast, ShapeOverlap,
    ShapeSweep,
};
use plana_physics::surface::SurfaceType;

use crate::{Stage, assert_near, ball_of, box_of, place};

const FAR: f64 = 50_000.0;

fn down_from(at: [f64; 3]) -> Raycast<'static> {
    Raycast {
        origin: place(at),
        ..Raycast::default()
    }
}

#[test]
fn a_ray_finds_what_it_meets_far_from_the_origin() {
    let mut stage = Stage::new();
    let ground = Collider {
        surface: SurfaceType::Metal,
        ..box_of([5.0, 0.5, 5.0])
    };
    let ground = stage.spawn([FAR, 0.0, -FAR], ground);
    let ball = stage.spawn_body([FAR, 6.0, -FAR], ball_of(0.5), RigidBody::default());
    stage.step(1);
    let physics = stage.physics();
    let ray = down_from([FAR, 10.0, -FAR]);
    let hit = physics.raycast_closest(&ray).unwrap();
    assert_eq!((hit.entity, hit.normal), (ball, Vec3::Y));
    let ray = Raycast {
        filter: PhysicsQueryFilter {
            ignore: &[ball],
            ..PhysicsQueryFilter::default()
        },
        ..ray
    };
    let hit = physics.raycast_closest(&ray).unwrap();
    assert_eq!((hit.entity, hit.surface), (ground, SurfaceType::Metal));
    assert_near(hit.position.y, 0.5, 1e-6);
    assert_near(hit.distance_m, 9.5, 1e-6);
    assert_eq!(hit.layer, StringId::new("default"));
}

#[test]
fn all_hits_come_in_the_order_of_the_ray() {
    let mut stage = Stage::new();
    let boxes = [3.0, 1.0, 2.0].map(|y| stage.spawn([0.0, y, 0.0], box_of([1.0, 0.1, 1.0])));
    stage.step(1);
    let hits = stage.physics().raycast_all(&down_from([0.0, 5.0, 0.0]));
    let found: Vec<_> = hits.iter().map(|hit| hit.entity).collect();
    assert_eq!(found, [boxes[0], boxes[2], boxes[1]]);
    let between = Raycast::between(
        place([0.0, 5.0, 0.0]),
        place([0.0, 1.0, 0.0]),
        0.5,
        PhysicsQueryFilter::default(),
    );
    assert_eq!(stage.physics().raycast_all(&between).len(), 2);
    let nowhere = Raycast::between(between.origin, between.origin, 0.0, between.filter);
    assert_eq!(stage.physics().raycast_closest(&nowhere), None);
}

#[test]
fn a_filter_picks_layers_motions_and_sensors() {
    let mut stage = Stage::new();
    let still = stage.spawn([0.0, 0.0, 0.0], box_of([1.0, 0.1, 1.0]));
    let kinematic = RigidBody {
        motion_kind: BodyMotionKind::Kinematic,
        ..RigidBody::default()
    };
    let lift = stage.spawn_body([0.0, 1.0, 0.0], box_of([1.0, 0.1, 1.0]), kinematic);
    let sensor = stage.spawn([0.0, 2.0, 0.0], box_of([1.0, 0.1, 1.0]));
    stage.world.insert(sensor, Sensor::default());
    let hitbox = Collider {
        layer: StringId::new("hitbox"),
        ..box_of([1.0, 0.1, 1.0])
    };
    let hitbox = stage.spawn([0.0, 3.0, 0.0], hitbox);
    stage.step(1);
    let physics = stage.physics();
    let find = |filter| {
        let ray = Raycast {
            filter,
            ..down_from([0.0, 5.0, 0.0])
        };
        physics
            .raycast_closest(&ray)
            .map(|hit| (hit.entity, hit.is_sensor))
    };
    let all = PhysicsQueryFilter::default();
    assert_eq!(find(all), Some((hitbox, false)));
    let layers = physics.world().layer_mask([StringId::new("default")]);
    let on_default = PhysicsQueryFilter { layers, ..all };
    assert_eq!(find(on_default), Some((lift, false)));
    let include_sensors = true;
    let with_sensors = PhysicsQueryFilter {
        include_sensors,
        ..on_default
    };
    assert_eq!(find(with_sensors), Some((sensor, true)));
    let motions = MotionMask::STATIC;
    let what_stands = PhysicsQueryFilter {
        motions,
        ..on_default
    };
    assert_eq!(find(what_stands), Some((still, false)));
}

#[test]
fn a_shape_swept_along_a_line_stops_where_it_touches() {
    let mut stage = Stage::new();
    let wall = stage.spawn([5.0, 1.0, 0.0], box_of([0.5, 2.0, 2.0]));
    let behind = stage.spawn([8.0, 1.0, 0.0], box_of([0.5, 2.0, 2.0]));
    stage.step(1);
    let shapes = [
        ProbeShape::Sphere { radius_m: 0.35 },
        ProbeShape::Capsule {
            radius_m: 0.35,
            half_height_m: 0.55,
        },
        ProbeShape::Box {
            half_extents_m: Vec3::new(0.35, 0.5, 0.5),
        },
    ];
    for shape in shapes {
        let sweep = ShapeSweep {
            shape,
            rotation: Quat::IDENTITY,
            start: place([0.0, 1.0, 0.0]),
            end: place([10.0, 1.0, 0.0]),
            filter: PhysicsQueryFilter::default(),
        };
        let hit = stage.physics().sweep_closest(&sweep).unwrap();
        assert_eq!(hit.entity, wall);
        assert_near(hit.center.x, 4.15, 1e-3);
        assert_near(hit.fraction, 0.415, 1e-4);
        assert_near(hit.contact_point.x, 4.5, 1e-3);
        assert_near(hit.normal.x.into(), -1.0, 1e-3);
        let all = stage.physics().sweep_all(&sweep);
        let found: Vec<_> = all.iter().map(|hit| hit.entity).collect();
        assert_eq!(found, [wall, behind]);
        assert_near(all[0].fraction, hit.fraction, 1e-9);
        assert_near(all[0].normal.x.into(), -1.0, 1e-3);
    }
}

#[test]
fn a_shape_finds_every_body_it_overlaps_and_the_way_out() {
    let mut stage = Stage::new();
    let floor = stage.floor();
    let ball = stage.spawn([1.0, 0.5, 0.0], ball_of(0.5));
    stage.spawn([10.0, 0.5, 0.0], ball_of(0.5));
    stage.step(1);
    let shapes = [
        ProbeShape::Sphere { radius_m: 0.6 },
        ProbeShape::Capsule {
            radius_m: 0.6,
            half_height_m: 0.005,
        },
        ProbeShape::Box {
            half_extents_m: Vec3::splat(0.6),
        },
    ];
    for shape in shapes {
        let overlap = ShapeOverlap {
            shape,
            rotation: Quat::IDENTITY,
            center: place([0.0, 0.5, 0.0]),
            filter: PhysicsQueryFilter::default(),
        };
        let hits = stage.physics().overlap(&overlap);
        let found: Vec<_> = hits.iter().map(|hit| hit.entity).collect();
        assert_eq!(found, [floor, ball]);
        assert_near(hits[0].penetration_depth_m.into(), 0.1, 0.006);
        assert_near(hits[0].penetration_normal.y.into(), 1.0, 1e-3);
        assert_near(hits[0].contact_point.y, 0.0, 1e-3);
    }
}

#[test]
fn the_closest_point_is_on_the_body_or_where_one_stands_in_it() {
    let mut stage = Stage::new();
    let block = stage.spawn([0.0, 0.0, 0.0], box_of([1.0, 1.0, 1.0]));
    let nothing = stage.world.spawn("nothing");
    stage.step(1);
    let physics = stage.physics();
    let closest = |from| physics.find_closest_point(block, place(from)).unwrap();
    assert_eq!(closest([3.0, 0.5, 0.0]), place([1.0, 0.5, 0.0]));
    assert_eq!(closest([0.2, 0.5, 0.0]), place([0.2, 0.5, 0.0]));
    assert_eq!(physics.find_closest_point(nothing, place([0.0; 3])), None);
}

#[test]
fn queries_pass_through_an_entity_from_the_moment_it_is_despawned() {
    let mut stage = Stage::new();
    let block = stage.spawn([0.0, 0.0, 0.0], box_of([1.0, 1.0, 1.0]));
    stage.step(1);
    let ray = down_from([0.0, 5.0, 0.0]);
    assert!(stage.physics().raycast_closest(&ray).is_some());
    stage.world.despawn(block);
    let physics = stage.physics();
    assert_eq!(physics.raycast_closest(&ray), None);
    assert_eq!(
        physics.collect_navigation_geometry(),
        NavigationGeometry::default()
    );
    let next = stage.spawn([0.0, 1.0, 0.0], box_of([1.0, 1.0, 1.0]));
    stage.step(1);
    let hit = stage.physics().raycast_closest(&ray).unwrap();
    assert_eq!(hit.entity, next);
}

#[test]
fn every_query_passes_through_a_character_that_is_gone() {
    let mut stage = Stage::new();
    let front = stage.spawn_character([0.0; 3]);
    let behind = stage.spawn([5.0, 0.0, 0.0], box_of([0.5, 0.5, 0.5]));
    stage.step(1);
    stage.world.despawn(front);
    let physics = stage.physics();
    let ray = Raycast {
        origin: place([-5.0, 0.3, 0.0]),
        direction: Vec3::X,
        max_distance_m: 15.0,
        ..Raycast::default()
    };
    let hits = physics.raycast_all(&ray);
    assert_eq!(
        hits.iter().map(|hit| hit.entity).collect::<Vec<_>>(),
        [behind]
    );
    let sweep = ShapeSweep {
        shape: ProbeShape::Sphere { radius_m: 0.1 },
        rotation: Quat::IDENTITY,
        start: ray.origin,
        end: place([10.0, 0.3, 0.0]),
        filter: PhysicsQueryFilter::default(),
    };
    assert_eq!(physics.sweep_closest(&sweep).unwrap().entity, behind);
    assert_eq!(physics.sweep_all(&sweep).len(), 1);
    let overlap = ShapeOverlap {
        shape: ProbeShape::Sphere { radius_m: 1.0 },
        rotation: Quat::IDENTITY,
        center: place([0.0, 0.3, 0.0]),
        filter: PhysicsQueryFilter::default(),
    };
    assert_eq!(physics.overlap(&overlap), []);
}

#[test]
fn a_body_is_found_where_it_was_put_before_the_next_step() {
    let mut stage = Stage::new();
    let block = stage.spawn([0.0, 0.0, 0.0], box_of([1.0, 1.0, 1.0]));
    stage.step(1);
    stage.put(block, [100.0, 0.0, 0.0]);
    stage.hold(1);
    let physics = stage.physics();
    assert_eq!(physics.raycast_closest(&down_from([0.0, 5.0, 0.0])), None);
    let hit = physics.raycast_closest(&down_from([100.0, 5.0, 0.0]));
    assert_eq!(hit.unwrap().entity, block);
}

#[test]
fn navigation_gets_the_triangles_of_what_stands_and_blocks() {
    let mut stage = Stage::new();
    stage.spawn([1500.0, 0.0, 0.0], box_of([2.0, 0.5, 2.0]));
    stage.spawn_body([1500.0, 5.0, 0.0], ball_of(0.5), RigidBody::default());
    let sensor = stage.spawn([1500.0, 0.0, 0.0], box_of([9.0, 9.0, 9.0]));
    stage.world.insert(sensor, Sensor::default());
    let ramp = Collider {
        shape: ColliderShapeKind::StaticTriangleMesh,
        mesh_asset_path: Some(MeshPath::from_text("engine://primitives/ramp")),
        ..Collider::default()
    };
    stage.spawn([1510.0, 0.0, 0.0], ramp);
    stage.step(1);
    let geometry = stage.physics().collect_navigation_geometry();
    assert_eq!(geometry.origin, place([1024.0, 0.0, 0.0]));
    assert!(geometry.triangles.len() > 12);
    let highest = geometry
        .triangles
        .as_flattened()
        .iter()
        .fold(0.0, |top: f32, at| top.max(at.y));
    assert_near(highest.into(), 0.5, 1e-5);
    for corners in geometry.triangles.iter().take(12) {
        let normal = (corners[1] - corners[0]).cross(corners[2] - corners[0]);
        let outward = corners[0] - Vec3::new(476.0, 0.0, 0.0);
        assert!(normal.dot(outward) > 0.0, "a triangle faces inward");
    }
}

#[test]
fn a_falling_body_comes_to_rest_and_sleeps() {
    let mut stage = Stage::new();
    stage.floor();
    let crate_body = stage.spawn_body([0.0, 3.0, 0.0], box_of([0.5; 3]), RigidBody::default());
    stage.step(20);
    let runtime = stage.world.expect::<RigidBodyRuntime>(crate_body);
    assert!(runtime.linear_velocity_mps.y < -2.5);
    assert!(stage.physics().world().is_body_active(crate_body));
    stage.step(300);
    assert_near(stage.position(crate_body).y, 0.5, 0.01);
    assert!(!stage.physics().world().is_body_active(crate_body));
}

#[test]
fn a_ray_without_an_end_hits_the_floor() {
    let mut stage = Stage::new();
    stage.floor();
    stage.step(1);
    let hits = |max_distance_m| {
        let ray = Raycast {
            origin: place([0.0, 5.0, 0.0]),
            max_distance_m,
            ..Raycast::default()
        };
        stage.physics().raycast_closest(&ray).is_some()
    };
    assert!(hits(f64::INFINITY));
    assert!(!hits(f64::NAN) && !hits(0.0) && !hits(f64::NEG_INFINITY));
}
