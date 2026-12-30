//! Ground that is made of several meshes side by side.

use std::ops::Range;

use plana_asset::mesh::Mesh;
use plana_core::math::{Vec2, Vec3};
use plana_physics::character::CharacterMoveInput;
use plana_physics::components::{ColliderShapeKind, RigidBody};
use plana_world::entity::EntityId;

use crate::colliders::{mesh_collider, mesh_of, stage_with_assets};
use crate::{Stage, assert_near, ball_of, box_of};

pub fn hill_m(x: f32, z: f32) -> f32 {
    2.5 * (x * 0.13).sin() * (z * 0.09).cos()
}

/// Cells of 1 m between these places, whose triangles face up.
pub fn grid_mesh(x: Range<i32>, z: Range<i32>, height_m: fn(f32, f32) -> f32) -> Mesh {
    let across = x.len() as u32 + 1;
    let corners = (z.start..=z.end).flat_map(|row| {
        x.clone()
            .chain([x.end])
            .map(move |column| [column as f32, row as f32])
    });
    let points = corners.map(|[x, z]| [x, height_m(x, z), z]);
    let cells = (0..z.len() as u32)
        .flat_map(|row| (0..across - 1).map(move |column| row * across + column));
    let corners_of = |first| [0, across, 1, 1, across, across + 1].map(|corner| first + corner);
    let indices: Vec<u32> = cells.flat_map(corners_of).collect();
    mesh_of(points, &indices)
}

/// Ground of 48 m by 32 m, in as many meshes as there are borders and one more.
fn with_ground(borders: &[i32], height_m: fn(f32, f32) -> f32, act: impl FnOnce(&mut Stage)) {
    let (mut stage, assets) = stage_with_assets();
    let ends = [&[-24], borders, &[24]].concat();
    let mut leases = Vec::new();
    for (index, ends) in ends.windows(2).enumerate() {
        let path = format!("game://test/ground.terrain.json/tile_{index}");
        let mesh = grid_mesh(ends[0]..ends[1], -16..16, height_m);
        leases.push(assets.add_made(&path, mesh));
        let ground = mesh_collider(ColliderShapeKind::StaticTriangleMesh, &path);
        stage.spawn([0.0; 3], ground);
    }
    act(&mut stage);
}

/// Where it is in each tick, and how it turns there.
fn roll(borders: &[i32], height_m: fn(f32, f32) -> f32, ball: bool) -> Vec<[f64; 3]> {
    let mut places = Vec::new();
    with_ground(borders, height_m, |stage| {
        let shape = if ball {
            ball_of(0.35)
        } else {
            box_of([0.4, 0.2, 0.4])
        };
        let fast = RigidBody {
            initial_linear_velocity_mps: Vec3::new(12.0, 0.0, 0.3),
            ..RigidBody::default()
        };
        let start_m = f64::from(height_m(-15.0, 0.4)) + if ball { 0.36 } else { 0.45 };
        let body = stage.spawn_body([-15.0, start_m, 0.4], shape, fast);
        places = follow(stage, body, 120);
    });
    places
}

fn follow(stage: &mut Stage, entity: EntityId, ticks: usize) -> Vec<[f64; 3]> {
    let place = |_| {
        stage.step(1);
        let place = stage.position(entity);
        [place.x, place.y, place.z]
    };
    (0..ticks).map(place).collect()
}

#[test]
fn a_ball_rolls_over_the_border_of_two_meshes_as_over_one() {
    for (height_m, margin_m) in [(hill_m as fn(f32, f32) -> f32, 0.01), (|_, _| 0.0, 1e-3)] {
        let whole = roll(&[], height_m, true);
        let reached_m = whole.last().unwrap()[0];
        assert!(reached_m > -1.0, "{reached_m}");
        for in_parts in [&[-8][..], &[-12, -8, -4, -2]] {
            for (tick, (one, other)) in whole.iter().zip(roll(in_parts, height_m, true)).enumerate()
            {
                for axis in 0..3 {
                    let off_m = (one[axis] - other[axis]).abs();
                    assert!(off_m < margin_m, "tick {tick}: {one:?} {other:?}");
                }
            }
        }
    }
}

#[test]
fn a_box_slides_over_the_border_of_two_flat_meshes_without_a_bump() {
    let places = roll(&[-14, -13, -12, -11], |_, _| 0.0, false);
    assert!(places.last().unwrap()[0] > -10.0);
    for [_, height_m, _] in &places[30..] {
        assert_near(*height_m, 0.2, 5e-3);
    }
}

#[test]
fn a_character_walks_over_the_border_of_two_meshes_as_over_one() {
    let walk = |borders: &[i32]| {
        let mut places = Vec::new();
        with_ground(borders, hill_m, |stage| {
            let start_m = f64::from(hill_m(-6.0, 0.4)) + 1.0;
            let walker = stage.spawn_character([-6.0, start_m, 0.4]);
            stage.step(30);
            let input = stage.world.get_mut::<CharacterMoveInput>(walker).unwrap();
            input.move_input = Vec2::X;
            places = follow(stage, walker, 240);
        });
        places
    };
    let whole = walk(&[]);
    let reached_m = whole.last().unwrap()[0];
    assert!(reached_m > -1.0, "{reached_m}");
    for (tick, (one, other)) in whole.iter().zip(walk(&[-5, -4, -2, -1])).enumerate() {
        for axis in 0..3 {
            let off_m = (one[axis] - other[axis]).abs();
            assert!(off_m < 0.01, "tick {tick}: {one:?} {other:?}");
        }
    }
}
