//! Rays, sweeps and overlaps meet the still things of a large level wherever these are, as in a level that is whole.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::uuid::Uuid;
use plana_physics::queries::{
    MotionMask, OverlapHit, Physics, PhysicsQueryFilter, ProbeShape, Raycast, RaycastHit,
    ShapeOverlap, ShapeSweep, SweepHit,
};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::arena::Play;
use crate::level_files::{began_from_file, disk_with_file, play_on};
use crate::streaming::{OTHER, ROWS, at, entity, find, frames_for, play_town, run, uuid};

/// Two walls across the lane that the hero runs along.
fn walls() -> Vec<Json> {
    let wall = |index: usize, z: f64| {
        let half = Json::from([6.0, 4.0, 0.5].map(Json::from).to_vec());
        let components = json_object! {
            "Transform": at(0.0, 4.0, z), "Collider": json_object! { "half_extents_m": half },
        };
        entity(uuid(OTHER, index), &format!("Wall {index}"), components)
    };
    vec![wall(1, -300.0), wall(2, -500.0)]
}

/// Before anyone plays it all of it is in the world.
fn open_whole_town() -> Play {
    let mut town = play_town(ROWS, walls());
    town.set_paused(true);
    town
}

fn uuid_of(play: &Play, entity: EntityId) -> Uuid {
    let uuid = play.world.entities().uuid_with_parked(entity);
    uuid.unwrap()
}
/// What moves is not there while it is far.
fn still() -> PhysicsQueryFilter<'static> {
    PhysicsQueryFilter {
        motions: MotionMask::STATIC,
        ..PhysicsQueryFilter::default()
    }
}

fn ray(height_m: f64, direction: Vec3) -> Raycast<'static> {
    Raycast {
        origin: WorldPosition::new(0.0, height_m, -20.0),
        direction,
        max_distance_m: 1000.0,
        filter: still(),
    }
}

/// What queries of every kind find along the lane and across the town.
fn ask_all(play: &Play) -> Vec<String> {
    let physics = Physics::of(&play.world).unwrap();
    let of_ray = |hit: RaycastHit| {
        let RaycastHit {
            position, normal, ..
        } = hit;
        format!("{} {position:?} {normal:?}", uuid_of(play, hit.entity))
    };
    let of_sweep = |hit: SweepHit| {
        let SweepHit { center, normal, .. } = hit;
        format!("{} {center:?} {normal:?}", uuid_of(play, hit.entity))
    };
    let of_overlap = |hit: OverlapHit| {
        let depth_m = hit.penetration_depth_m;
        format!("{} {depth_m}", uuid_of(play, hit.entity))
    };
    let mut found = Vec::new();
    let ways = [
        Vec3::NEG_Z,
        Vec3::new(0.0, 0.03, -1.0),
        Vec3::new(0.1, -0.002, -1.0),
        Vec3::new(-0.05, 0.0, -1.0),
    ];
    for way in ways {
        let ray = ray(2.0, way);
        let sweep = ShapeSweep {
            shape: ProbeShape::Sphere { radius_m: 0.7 },
            rotation: Quat::IDENTITY,
            start: ray.origin,
            end: ray.origin.translated(way * 900.0),
            filter: still(),
        };
        found.push(format!("ray {way}"));
        found.extend(physics.raycast_closest(&ray).map(of_ray));
        found.push("all on it".to_owned());
        found.extend(physics.raycast_all(&ray).into_iter().map(of_ray));
        found.push("sweep".to_owned());
        found.extend(physics.sweep_closest(&sweep).map(of_sweep));
        found.push("all on it".to_owned());
        found.extend(physics.sweep_all(&sweep).into_iter().map(of_sweep));
    }
    let overlap = ShapeOverlap {
        shape: ProbeShape::Sphere { radius_m: 40.0 },
        rotation: Quat::IDENTITY,
        center: WorldPosition::new(0.0, 0.0, -700.0),
        filter: still(),
    };
    found.extend(physics.overlap(&overlap).into_iter().map(of_overlap));
    found
}

fn first_on_lane(play: &Play) -> Option<Uuid> {
    let physics = Physics::of(&play.world).unwrap();
    let hit = physics.raycast_closest(&ray(2.0, Vec3::NEG_Z))?;
    Some(uuid_of(play, hit.entity))
}

#[test]
fn queries_find_in_a_divided_level_what_they_find_in_a_whole_one() {
    let mut whole = open_whole_town();
    whole.frames(5);
    assert_eq!(whole.world.entities().parked_count(), 0);
    let expected = ask_all(&whole);
    assert!(expected.len() > 25, "{expected:#?}");

    let mut divided = play_town(ROWS, walls());
    divided.frames(5);
    assert!(divided.world.entities().is_parked(uuid(OTHER, 2)));
    assert_eq!(ask_all(&divided), expected);
    let mut from_file = play_on(disk_with_file(walls()));
    assert!(began_from_file(&from_file));
    from_file.frames(5);
    assert_eq!(ask_all(&from_file), expected);
}

#[test]
fn a_ray_meets_a_far_wall_as_the_game_left_it() {
    let mut play = play_town(ROWS, walls());
    let (first, second) = (uuid(OTHER, 1), uuid(OTHER, 2));
    play.frames(5);
    assert_eq!(first_on_lane(&play), Some(first));
    run(&mut play, 1.0, frames_for(200.0));
    let wall = find(&play, first).unwrap();
    let mut place = play.world.get_mut::<Transform>(wall).unwrap();
    place.edit(|place| place.position.y = 7.5);
    assert_eq!(first_on_lane(&play), Some(first));
    play.frames(2);
    assert_eq!(
        first_on_lane(&play),
        Some(second),
        "it is above the ray now"
    );
    run(&mut play, -1.0, frames_for(700.0));
    assert!(play.world.entities().is_parked(first));
    // Long enough for the background to compare it with the file.
    for _ in 0..20 {
        assert_eq!(first_on_lane(&play), Some(second));
        play.frames(1);
    }
    let length_sec = play.rewind_position().length_sec;
    play.rewind(0.1);
    assert_eq!(first_on_lane(&play), Some(first));
    play.rewind(length_sec);
    assert_eq!(first_on_lane(&play), Some(second));
}
