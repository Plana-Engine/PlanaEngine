use std::collections::BTreeSet;
use std::sync::Arc;

use plana_asset::format::{
    ExtraVertex, MeshHeader, OctahedralNormal, StaticVertex, SubmeshRecord, vertex_flag,
};
use plana_asset::mesh::Mesh;
use plana_asset::terrain::GroundPoint;
use plana_core::angle::Degrees;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Mat4, Vec2, Vec3, Vec4};
use plana_physics::ground_cover::{CoverArea, GroundCover};
use plana_render::scene::{MeshCopies, MeshCopy, RenderScene};
use plana_render_extract::{GroundUnderCover, patch_size_m, place_ground_cover};
use plana_world::components::Mesh as MeshComponent;

use crate::is_near;
use crate::stage::{Stage, objects_of};

const CELLS_X: u32 = 64;
const CELLS_Z: u32 = 128;

/// 64 m by 128 m of round hills up to 12 m high; the first ground material changes to the second from West to East.
fn hills(raised_m: f32) -> Mesh {
    let mut mesh = Mesh {
        header: MeshHeader {
            vertex_flags: vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_COLOR0,
            bounds_min: [-32.0, -2.0 + raised_m, -64.0],
            bounds_max: [32.0, 12.0 + raised_m, 64.0],
            ..MeshHeader::default()
        },
        ..Mesh::default()
    };
    let height_m = |x: f32, z: f32| 5.0 + 7.0 * (x * 0.13).sin() * (z * 0.09).cos();
    for corner in 0..(CELLS_X + 1) * (CELLS_Z + 1) {
        let (column, row) = (corner % (CELLS_X + 1), corner / (CELLS_X + 1));
        let (x, z) = (column as f32 - 32.0, row as f32 - 64.0);
        let normal = Vec3::new(
            height_m(x - 0.5, z) - height_m(x + 0.5, z),
            1.0,
            height_m(x, z - 0.5) - height_m(x, z + 0.5),
        );
        mesh.vertices.push(StaticVertex {
            position: [x, height_m(x, z) + raised_m, z],
            normal: OctahedralNormal::new(normal),
            ..StaticVertex::default()
        });
        let second = column * 255 / CELLS_X;
        mesh.extra_vertices.push(ExtraVertex {
            color0_rgba8: (255 - second) | (second << 8),
            ..ExtraVertex::default()
        });
        if column < CELLS_X && row < CELLS_Z {
            let corners = [0, CELLS_X + 1, 1, 1, CELLS_X + 1, CELLS_X + 2];
            mesh.indices.extend(corners.map(|of_cell| corner + of_cell));
        }
    }
    let mut submesh = SubmeshRecord {
        vertex_count: mesh.vertices.len() as u32,
        ..SubmeshRecord::default()
    };
    submesh.lods[0].index_count = mesh.indices.len() as u32;
    mesh.submeshes = vec![submesh];
    mesh
}

fn sample(ground: &Mesh, x: f32, z: f32) -> GroundPoint {
    ground.ground_at(Vec2::new(x, z)).next().unwrap()
}

fn is_about(value: f32, expected: f32, share: f32) -> bool {
    (value - expected).abs() <= expected.abs() * share
}

fn square_cover(size_m: f32, spacing_m: f32) -> GroundCover {
    GroundCover {
        size_m: Vec2::splat(size_m),
        spacing_m,
        ..GroundCover::default()
    }
}

#[test]
fn ground_cover_fills_its_area_at_the_wanted_spacing() {
    let cover = GroundCover {
        size_m: Vec2::new(30.0, 12.0),
        ..square_cover(0.0, 0.5)
    };
    let placed = place_ground_cover(&cover, cover.whole_area(), &[]);
    let count = placed.copies.len() as f32;
    assert!(is_about(count, 30.0 * 12.0 * 4.0, 0.01), "{count}");
    assert!(placed.copies.iter().all(|copy| {
        copy.position.x.abs() <= 15.0
            && copy.position.z.abs() <= 6.0
            && copy.position.y == 0.0
            && (cover.min_scale..=cover.max_scale).contains(&copy.scale)
    }));
    assert!(placed.groups.len() < 20);
}

#[test]
fn ground_cover_gives_the_same_places_for_the_same_seed_only() {
    let first_place = |seed: u32| {
        let cover = GroundCover {
            seed,
            ..square_cover(8.0, 0.3)
        };
        place_ground_cover(&cover, cover.whole_area(), &[]).copies[0].position
    };
    assert_eq!(first_place(1), first_place(1));
    assert_ne!(first_place(1), first_place(2));
}

#[test]
fn a_part_of_a_patch_still_covers_all_of_it_evenly() {
    let cover = GroundCover {
        full_density_distance_m: 10.0,
        view_distance_m: 40.0,
        ..square_cover(8.0, 0.36)
    };
    let MeshCopies { copies, groups } = place_ground_cover(&cover, cover.whole_area(), &[]);
    let [group] = &groups[..] else {
        panic!("one patch");
    };
    for share in [1, 4, 8] {
        let taken = group.copies.len() / share;
        let mut counts = [0; 16];
        for copy in &copies[..taken] {
            let cell = |offset_m: f32| (((offset_m / 8.0 + 0.5) * 4.0) as usize).min(3);
            let offset_m = copy.position - group.center;
            counts[cell(offset_m.z) * 4 + cell(offset_m.x)] += 1;
        }
        let even = taken as f32 / 16.0;
        for count in counts {
            assert!((0.4 * even..=1.6 * even).contains(&(count as f32)));
        }
    }
    let distances = copies.iter().map(|copy| copy.visible_distance_m);
    let distances: Vec<_> = distances.collect();
    assert!(distances.is_sorted_by(|near, far| near >= far));
    assert!((distances[0] - 40.0).abs() < 0.1);
    assert!((distances[distances.len() - 1] - 10.0).abs() < 0.1);
}

#[test]
fn ground_cover_never_makes_more_copies_than_its_limit() {
    let cover = square_cover(500.0, 0.1);
    let placed = place_ground_cover(&cover, cover.whole_area(), &[]);
    assert!(is_about(placed.copies.len() as f32, 1.0e6, 0.01));
}

#[test]
fn ground_cover_in_clumps_leaves_gaps_and_is_the_same_each_time() {
    let even = square_cover(20.0, 0.4);
    let clumped = GroundCover {
        clump_size_m: Some(2.0),
        ..even.clone()
    };
    // Squares of half a meter in which nothing stands.
    let gaps = |cover: &GroundCover| {
        let placed = place_ground_cover(cover, cover.whole_area(), &[]);
        let square = |copy: &MeshCopy| {
            let at = ((copy.position + 10.0) * 2.0).floor();
            (at.x as i32, at.z as i32)
        };
        let filled: BTreeSet<_> = placed.copies.iter().map(square).collect();
        1600 - filled.len()
    };
    assert!(gaps(&clumped) > gaps(&even) * 3 / 2);
    assert_eq!(
        place_ground_cover(&clumped, clumped.whole_area(), &[]).copies,
        place_ground_cover(&clumped, clumped.whole_area(), &[]).copies
    );
}

#[test]
fn ground_cover_stands_on_the_terrain_where_its_layers_let_it() {
    let hills = hills(0.0);
    // The entity stands 3 m above the terrain's origin and 5 m beside it.
    let ground = GroundUnderCover {
        mesh: &hills,
        cover_to_ground: Mat4::from_translation(Vec3::new(5.0, 3.0, 0.0)),
    };
    let under = |position: Vec3| sample(&hills, position.x + 5.0, position.z);
    let mut cover = GroundCover {
        max_tilt_deg: Degrees(0.0),
        ..square_cover(40.0, 0.5)
    };
    let flattest = 25.0_f32.to_radians().cos();
    let everywhere = place_ground_cover(&cover, cover.whole_area(), &[ground]);
    let expected = everywhere.copies.iter().map(|copy| {
        let ground = under(copy.position);
        if ground.normal.y >= flattest {
            ground.layer_weights[1]
        } else {
            0.0
        }
    });
    let expected: f32 = expected.sum();

    cover.layer_density_scale = Vec4::new(0.0, 1.0, 0.0, 0.0);
    cover.max_slope_deg = Degrees(25.0);
    let placed = place_ground_cover(&cover, cover.whole_area(), &[ground]);
    let count = placed.copies.len();
    assert!(is_about(count as f32, expected, 0.1), "{count} {expected}");
    for copy in &placed.copies {
        let ground = under(copy.position);
        assert!((copy.position.y + 3.0 - ground.height_m).abs() < 1e-3);
        assert!(ground.normal.y >= flattest - 1e-4);
        assert!((copy.rotation * Vec3::Y).dot(ground.normal) > 0.999);
    }
    let west = placed.copies.iter().filter(|copy| copy.position.x < 0.0);
    assert!(west.count() < count / 2);
    for group in &placed.groups {
        let copies = &placed.copies[group.copies.start as usize..group.copies.end as usize];
        let mut distances_m = copies
            .iter()
            .map(|copy| (copy.position - group.center).length());
        assert!(distances_m.all(|distance_m| distance_m <= group.radius_m + 1e-3));
    }
}

#[test]
fn ground_cover_stands_on_the_highest_of_several_grounds() {
    let (low, high) = (hills(0.0), hills(3.0));
    let ground = |mesh, x| GroundUnderCover {
        mesh,
        cover_to_ground: Mat4::from_translation(Vec3::new(x, 0.0, 0.0)),
    };
    // The high one begins at the middle of the cover.
    let grounds = [ground(&low, 0.0), ground(&high, -32.0)];
    let cover = GroundCover {
        max_slope_deg: Degrees(90.0),
        ..square_cover(20.0, 0.5)
    };
    let placed = place_ground_cover(&cover, cover.whole_area(), &grounds);
    assert!(placed.copies.len() > 1000);
    for MeshCopy { position, .. } in placed.copies {
        let below = sample(&low, position.x, position.z).height_m;
        let top = if position.x >= 0.0 {
            below.max(sample(&high, position.x - 32.0, position.z).height_m)
        } else {
            below
        };
        assert!((position.y - top).abs() < 1e-3);
    }
}

#[test]
fn only_the_cover_on_edited_ground_is_placed_anew() {
    const PATHS: [&str; 2] = [
        "engine://test/west.terrain.json",
        "engine://test/east.terrain.json",
    ];
    let (mut stage, _) = Stage::with_camera();
    let _sources = PATHS.map(|path| stage.assets.add_made(path, hills(0.0)));
    let mesh = |path| MeshComponent {
        mesh_asset_path: Some(MeshPath::new(path)),
        ..MeshComponent::default()
    };
    let grass = [0, 1].map(|side| {
        let x = if side == 0 { -100.0 } else { 100.0 };
        let ground = stage.spawn("Hills", [x, 0.0, 0.0], mesh(PATHS[side]));
        assert!(stage.world.entities().is_alive(ground));
        let grass = stage.spawn("Grass", [x, 0.0, 0.0], square_cover(8.0, 0.5));
        stage.world.insert(grass, mesh("engine://primitives/box"));
        grass
    });
    stage.tick();
    let copies_in = |scene: &RenderScene| {
        grass.map(|grass| {
            let copies = objects_of(scene, grass)[0].copies.unwrap() as usize;
            scene.mesh_copies[copies].clone()
        })
    };
    let first = copies_in(&stage.draw());
    for copies in &first {
        let mut heights = copies.copies.iter().map(|copy| copy.position.y);
        assert!(heights.any(|height_m| height_m.abs() > 0.1));
    }
    let same = copies_in(&stage.draw());
    assert!((0..2).all(|side| Arc::ptr_eq(&same[side], &first[side])));

    let _edited = stage.assets.add_made(PATHS[1], hills(1.0));
    let edited = copies_in(&stage.draw());
    assert!(Arc::ptr_eq(&edited[0], &first[0]));
    let raised_m = edited[1].copies[0].position.y - first[1].copies[0].position.y;
    assert!(is_near(raised_m, 1.0), "{raised_m}");
}

#[test]
fn the_parts_of_a_ground_cover_grow_as_the_whole_does() {
    let cover = GroundCover {
        clump_size_m: Some(1.5),
        size_m: Vec2::new(100.0, 34.0),
        ..square_cover(0.0, 0.5)
    };
    let whole = cover.whole_area();
    let cut_m = whole.min_m.x + patch_size_m(&cover).x * 2.0;
    let left = CoverArea {
        max_m: Vec2::new(cut_m, whole.max_m.y),
        ..whole
    };
    let right = CoverArea {
        min_m: Vec2::new(cut_m, whole.min_m.y),
        ..whole
    };
    let places_in = |area: CoverArea| {
        let copies = place_ground_cover(&cover, area, &[]).copies;
        assert!(copies.len() > 100);
        let copies = copies.iter();
        let copies = copies.map(|copy| (copy.position.to_array(), copy.scale));
        copies.collect::<Vec<_>>()
    };
    let mut parts = [places_in(left), places_in(right)].concat();
    let mut expected = places_in(whole);
    for places in [&mut parts, &mut expected] {
        places.sort_by(|a, b| a.partial_cmp(b).expect("places are numbers"));
    }
    assert_eq!(parts, expected);
}
