//! The simple collision that is cooked for a mesh.

use std::f32::consts::{PI, TAU};

use plana_asset::mesh::MeshCollision;
use plana_cooker::collision::simple_collision;
use plana_cooker::cooking_cache::CookingCache;
use plana_core::math::{Quat, Vec3};

#[derive(Default)]
struct Shape {
    corners: Vec<Vec3>,
    indices: Vec<u32>,
}

impl Shape {
    fn cook(&self) -> MeshCollision {
        simple_collision(&self.corners, &self.indices, None)
    }

    fn add_box(&mut self, low: Vec3, high: Vec3) {
        let first = self.corners.len() as u32;
        self.corners.extend((0..8).map(|corner| {
            let side = |axis: usize| [low, high][corner >> axis & 1][axis];
            Vec3::new(side(0), side(1), side(2))
        }));
        const SIDES: [[u32; 4]; 6] = [
            [0, 4, 6, 2],
            [1, 3, 7, 5],
            [0, 1, 5, 4],
            [2, 6, 7, 3],
            [0, 2, 3, 1],
            [4, 5, 7, 6],
        ];
        for [a, b, c, d] in SIDES {
            let corners = [a, b, c, a, c, d];
            self.indices.extend(corners.map(|corner| first + corner));
        }
    }

    /// `place` gets shares from 0 to 1. The front is up for a sheet with its columns along X and its rows along Z.
    fn add_sheet(&mut self, columns: u32, rows: u32, place: impl Fn(f32, f32) -> Vec3) {
        let first = self.corners.len() as u32;
        for row in 0..=rows {
            for column in 0..=columns {
                let at = place(column as f32 / columns as f32, row as f32 / rows as f32);
                self.corners.push(at);
            }
        }
        for row in 0..rows {
            for column in 0..columns {
                let corner = first + row * (columns + 1) + column;
                let below = corner + columns + 1;
                let corners = [corner, below, corner + 1, corner + 1, below, below + 1];
                self.indices.extend(corners);
            }
        }
    }
}

/// Nothing in many directions separates it from the corners.
fn is_in(hull: &[Vec3], point: Vec3) -> bool {
    (0..2000).all(|step| {
        let y = 1.0 - (step as f32 + 0.5) / 1000.0;
        let (sin, cos) = (step as f32 * 2.4).sin_cos();
        let across = (1.0 - y * y).sqrt();
        let way = Vec3::new(across * cos, y, across * sin);
        hull.iter().any(|corner| corner.dot(way) >= point.dot(way))
    })
}

/// A barrel, wide in the middle, of 60 rings with 90 corners each.
fn barrel() -> Shape {
    let mut barrel = Shape::default();
    let ring = |angle: f32, height: f32, radius: f32| {
        let (sin, cos) = (angle * TAU).sin_cos();
        Vec3::new(radius * cos, height, radius * sin)
    };
    let radius_at = |height: f32| 0.7 - 0.2 * height * height;
    barrel.add_sheet(90, 60, |around, down| {
        let height = 1.0 - 2.0 * down;
        ring(-around, height, radius_at(height))
    });
    barrel.add_sheet(90, 1, |around, out| ring(-around, 1.0, out * 0.5));
    barrel.add_sheet(90, 1, |around, out| ring(around, -1.0, out * 0.5));
    barrel
}

#[test]
fn a_convex_mesh_gets_one_hull_of_its_size_with_few_corners() {
    let collision = barrel().cook();
    assert!(!collision.needs_triangles);
    let [hull] = &collision.hulls[..] else {
        panic!("{} hulls", collision.hulls.len());
    };
    assert!((60..=128).contains(&hull.len()), "{}", hull.len());
    for (way, reach) in [(Vec3::Y, 1.0), (Vec3::X, 0.7), (Vec3::NEG_Z, 0.7)] {
        let farthest = hull
            .iter()
            .map(|corner| corner.dot(way))
            .fold(0.0, f32::max);
        assert!((farthest - reach).abs() < 0.03, "{way}: {farthest}");
    }
}

#[test]
fn a_shell_without_a_bottom_is_solid_and_a_bowl_is_not() {
    let wall = |out: f32, height: f32, turns: f32| {
        move |around: f32, down: f32| {
            let (sin, cos) = (turns * around * TAU).sin_cos();
            Vec3::new(out * cos, height * (1.0 - down), out * sin)
        }
    };
    let disc = |out: f32, height: f32| {
        move |around: f32, share: f32| {
            let (sin, cos) = (-around * TAU).sin_cos();
            Vec3::new(share * out * cos, height, share * out * sin)
        }
    };
    let mut bell = Shape::default();
    bell.add_sheet(24, 6, wall(0.5, 1.0, -1.0));
    bell.add_sheet(24, 4, disc(0.5, 1.0));
    // The edge of the wood goes round into the hollow, but not up there.
    bell.add_sheet(24, 1, wall(0.45, 0.04, 1.0));
    assert_eq!(bell.cook().hulls.len(), 1);

    let mut bowl = Shape::default();
    bowl.add_sheet(24, 6, wall(0.5, 1.0, -1.0));
    bowl.add_sheet(24, 6, wall(0.45, 1.0, 1.0));
    bowl.add_sheet(24, 4, disc(0.45, 0.05));
    let middle = Vec3::new(0.0, 0.6, 0.0);
    let hulls = bowl.cook().hulls;
    assert!(!hulls.iter().any(|hull| is_in(hull, middle)));
}

#[test]
fn a_wall_inside_a_closed_thing_adds_nothing() {
    let mut chest = Shape::default();
    chest.add_box(Vec3::new(-0.4, 0.0, -0.4), Vec3::new(0.4, 1.0, 0.4));
    let closed = chest.cook();
    assert_eq!(closed.hulls.len(), 1);
    chest.add_sheet(48, 6, |around, down| {
        let (sin, cos) = (around * TAU).sin_cos();
        Vec3::new(0.35 * cos, 0.95 - 0.9 * down, 0.35 * sin)
    });
    assert_eq!(chest.cook(), closed);
}

#[test]
fn a_window_stays_open() {
    let mut frame = Shape::default();
    frame.add_box(Vec3::new(-1.0, 0.0, -0.1), Vec3::new(1.0, 0.2, 0.1));
    frame.add_box(Vec3::new(-1.0, 1.8, -0.1), Vec3::new(1.0, 2.0, 0.1));
    frame.add_box(Vec3::new(-1.0, 0.2, -0.1), Vec3::new(-0.8, 1.8, 0.1));
    frame.add_box(Vec3::new(0.8, 0.2, -0.1), Vec3::new(1.0, 1.8, 0.1));
    let collision = frame.cook();
    assert!(!collision.needs_triangles);
    let blocks = |x, y| {
        let mut hulls = collision.hulls.iter();
        hulls.any(|hull| is_in(hull, Vec3::new(x, y, 0.0)))
    };
    assert!(!blocks(0.0, 1.0) && !blocks(0.7, 0.3) && !blocks(-0.7, 1.7));
    assert!(blocks(0.0, 0.1) && blocks(0.0, 1.9) && blocks(-0.9, 1.0) && blocks(0.9, 1.0));
}

#[test]
fn what_is_nearly_a_box_gets_a_box_and_a_post_stays_round() {
    let turn = Quat::from_axis_angle(Vec3::new(1.0, 2.0, 0.5).normalize(), 0.8);
    let half = Vec3::new(0.3, 1.5, 0.2);
    let mut worn = Shape::default();
    worn.add_box(-half, half);
    // Its sides swell and one corner is worn off.
    worn.add_sheet(8, 8, |x, y| {
        let swell = 0.01 * (x * PI).sin() * (y * PI).sin();
        Vec3::new((x - 0.5) * 0.6, (0.5 - y) * 3.0, 0.2 + swell)
    });
    worn.corners[7] -= Vec3::splat(0.02);
    for corner in &mut worn.corners {
        *corner = turn * *corner;
    }
    let hulls = worn.cook().hulls;
    assert_eq!(hulls.len(), 1);
    assert_eq!(hulls[0].len(), 8);
    for corner in &hulls[0] {
        let off = (turn.inverse() * corner).abs() - half;
        assert!(off.abs().max_element() < 0.03, "{off}");
    }

    let mut post = Shape::default();
    let ring = |around: f32, height: f32, out: f32| {
        let (sin, cos) = (around * TAU).sin_cos();
        Vec3::new(out * cos, height, out * sin)
    };
    post.add_sheet(16, 1, |around, down| ring(-around, 1.0 - down, 0.02));
    post.add_sheet(16, 1, |around, out| ring(-around, 1.0, 0.02 * out));
    post.add_sheet(16, 1, |around, out| ring(around, 0.0, 0.02 * out));
    assert!(post.cook().hulls[0].len() > 8);
}

#[test]
fn a_bent_thing_is_cut_and_a_sheet_gets_some_thickness() {
    let mut corner = Shape::default();
    corner.add_box(Vec3::ZERO, Vec3::new(2.0, 0.2, 0.5));
    corner.add_box(Vec3::ZERO, Vec3::new(0.2, 2.0, 0.5));
    let collision = corner.cook();
    assert!((2..=4).contains(&collision.hulls.len()));
    let inside = Vec3::new(1.0, 1.0, 0.25);
    assert!(!collision.hulls.iter().any(|hull| is_in(hull, inside)));

    let mut sheet = Shape::default();
    sheet.add_sheet(4, 4, |x, z| Vec3::new(x, 0.0, z));
    let collision = sheet.cook();
    assert!(!collision.needs_triangles);
    assert_eq!(collision.hulls.len(), 1);
    let heights = collision.hulls[0].iter().map(|corner| corner.y);
    let (low, high) = heights.fold((0.0_f32, 0.0_f32), |(low, high), y| {
        (low.min(y), high.max(y))
    });
    assert_eq!(high, 0.0);
    assert!((-0.02..=-0.005).contains(&low), "{low}");
}

#[test]
fn a_landscape_keeps_its_triangles() {
    let mut hills = Shape::default();
    hills.add_sheet(120, 120, |x, z| {
        let (x, z) = (x * 120.0, z * 120.0);
        Vec3::new(x, 2.0 * (x * 0.35).sin() * (z * 0.35).cos(), z)
    });
    let collision = hills.cook();
    assert!(collision.needs_triangles, "{} hulls", collision.hulls.len());
    assert_eq!(collision.hulls.len(), 1);

    let mut flat = Shape::default();
    flat.add_sheet(12, 12, |x, z| Vec3::new(x * 120.0, 0.0, z * 120.0));
    let collision = flat.cook();
    assert!(!collision.needs_triangles);
    assert_eq!(collision.hulls.len(), 1);
}

#[test]
fn the_number_of_threads_changes_nothing() {
    let mut shape = barrel();
    shape.add_box(Vec3::new(-2.0, -0.1, -0.1), Vec3::new(2.0, 0.1, 0.1));
    shape.add_box(Vec3::new(1.8, -1.0, -0.4), Vec3::new(2.0, 1.0, 0.4));
    let alone = rayon::ThreadPoolBuilder::new()
        .num_threads(1)
        .build()
        .unwrap();
    assert_eq!(alone.install(|| shape.cook()), shape.cook());
}

#[test]
fn a_collision_from_the_cache_is_the_same() {
    let folder = tempfile::tempdir().unwrap();
    let cache = CookingCache::new(folder.path().to_owned());
    let mut shape = barrel();
    shape.add_box(Vec3::new(-2.0, -0.1, -0.1), Vec3::new(2.0, 0.1, 0.1));
    for _ in 0..2 {
        let cached = simple_collision(&shape.corners, &shape.indices, Some(&cache));
        assert_eq!(cached, shape.cook());
        assert_eq!(folder.path().read_dir().unwrap().count(), 1);
    }
}
