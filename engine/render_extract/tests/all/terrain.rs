use std::collections::BTreeSet;
use std::sync::Arc;

use plana_asset::format::{LodSlice, TerrainHeader};
use plana_asset::mesh::Mesh;
use plana_asset::terrain::{Terrain as TerrainAsset, TerrainSample};
use plana_core::angle::Degrees;
use plana_core::asset_path::{MaterialPath, MeshPath, TerrainPath};
use plana_core::math::{Mat4, Vec2, Vec3, Vec4};
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_physics::terrain::{GroundCover, Terrain, TerrainLayer};
use plana_render::scene::{MeshCopies, MeshCopy, ObjectShape};
use plana_render_extract::{
    GroundUnderCover, is_same_tile, make_terrain_material, make_terrain_tile, place_ground_cover,
};
use plana_world::components::Mesh as MeshComponent;

use crate::is_near;
use crate::stage::{Stage, objects_of};

/// 64 m by 128 m of round hills up to 12 m high; the first ground material changes to the second from West to East.
fn hills() -> TerrainAsset {
    let header = TerrainHeader {
        sample_count_x: 65,
        sample_count_z: 129,
        cell_size_m: 1.0,
        lowest_m: -2.0,
        highest_m: 12.0,
    };
    let mut terrain = TerrainAsset {
        header,
        ..TerrainAsset::default()
    };
    for z in 0..header.sample_count_z {
        for x in 0..header.sample_count_x {
            let share = 0.5 + 0.5 * (x as f32 * 0.13).sin() * (z as f32 * 0.09).cos();
            terrain.heights.push((share * 65535.0).round() as u16);
            let second = x * 255 / 64;
            terrain
                .layer_weights_rgba8
                .push((255 - second) | (second << 8));
        }
    }
    terrain
}

fn sample(terrain: &TerrainAsset, x: f32, z: f32) -> TerrainSample {
    terrain.sample(Vec2::new(x, z)).unwrap()
}

fn is_about(value: f32, expected: f32, share: f32) -> bool {
    (value - expected).abs() <= expected.abs() * share
}

/// The area seen from above, and how far the triangles that face up lie from the terrain at most.
fn measure_level(terrain: &TerrainAsset, mesh: &Mesh, lod: &LodSlice) -> (f32, f32) {
    let (mut area_m2, mut furthest_m) = (0.0_f32, 0.0_f32);
    let indices = &mesh.indices[lod.first_index as usize..][..lod.index_count as usize];
    for triangle in indices.as_chunks::<3>().0 {
        let corner = |index: usize| Vec3::from(mesh.vertices[triangle[index] as usize].position);
        let [a, b, c] = [corner(0), corner(1), corner(2)];
        let from_above_m2 = 0.5 * (b - a).cross(c - a).y;
        assert!(from_above_m2 >= -1e-3);
        if from_above_m2 < 1e-3 {
            continue; // a skirt
        }
        area_m2 += from_above_m2;
        let middle = (a + b + c) / 3.0;
        let ground_m = sample(terrain, middle.x, middle.z).height_m;
        furthest_m = furthest_m.max((ground_m - middle.y).abs());
    }
    (area_m2, furthest_m)
}

#[test]
fn every_level_of_a_tile_covers_it_and_stays_within_its_stated_error() {
    let hills = hills();
    let tile = make_terrain_tile(&hills, [0, 1], "engine://test/ground".to_owned());
    let [submesh] = tile.submeshes[..] else {
        panic!("one submesh");
    };
    let longest_side_m = submesh.bounds_max[0] - submesh.bounds_min[0];
    assert!(is_near(longest_side_m, 64.0));
    let mut last_error_m = -1.0;
    for lod in &submesh.lods {
        let (area_m2, furthest_m) = measure_level(&hills, &tile, lod);
        let error_m = lod.simplify_error_relative * longest_side_m;
        assert!(is_about(area_m2, 64.0 * 64.0, 1e-4), "{area_m2}");
        assert!(furthest_m <= error_m + 1e-3, "{furthest_m} {error_m}");
        assert!(error_m > last_error_m);
        last_error_m = error_m;
    }
}

#[test]
fn only_the_tiles_around_an_edited_corner_count_as_changed() {
    let before = hills();
    let edited = |x: usize, z: usize| {
        let mut after = before.clone();
        after.heights[z * 65 + x] ^= 0x100;
        after
    };
    let after = edited(30, 30);
    assert!(!is_same_tile(&before, &after, [0, 0]));
    assert!(is_same_tile(&before, &after, [0, 1]));
    // One cell from the edge between the two: the normals on the edge change in both.
    let after = edited(30, 63);
    assert!(!is_same_tile(&before, &after, [0, 0]));
    assert!(!is_same_tile(&before, &after, [0, 1]));
}

#[test]
fn terrain_layers_keep_their_order_and_get_tile_sizes_that_repeat_evenly() {
    let layer = |path: &'static str, tile_size_m| TerrainLayer {
        material_asset_path: MaterialPath::new(path),
        tile_size_m,
        mud_depth_m: 0.0,
    };
    let layers = [
        layer("game://materials/grass", 3.0),
        layer("game://materials/rock", 2.0),
    ];
    let material = make_terrain_material(&layers, "weights".to_owned());
    assert_eq!(
        material.layer_materials,
        ["game://materials/grass", "game://materials/rock", "", ""]
    );
    assert!(is_near(material.record.custom_params[0], 256.0 / 85.0));
    assert!(is_near(material.record.custom_params[1], 2.0));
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
    let placed = place_ground_cover(&cover, None);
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
        place_ground_cover(&cover, None).copies[0].position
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
    let MeshCopies { copies, groups } = place_ground_cover(&cover, None);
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
    let placed = place_ground_cover(&square_cover(500.0, 0.1), None);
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
        let placed = place_ground_cover(cover, None);
        let square = |copy: &MeshCopy| {
            let at = ((copy.position + 10.0) * 2.0).floor();
            (at.x as i32, at.z as i32)
        };
        let filled: BTreeSet<_> = placed.copies.iter().map(square).collect();
        1600 - filled.len()
    };
    assert!(gaps(&clumped) > gaps(&even) * 3 / 2);
    assert_eq!(
        place_ground_cover(&clumped, None).copies,
        place_ground_cover(&clumped, None).copies
    );
}

#[test]
fn ground_cover_stands_on_the_terrain_where_its_layers_let_it() {
    let hills = hills();
    // The entity stands 3 m above the terrain's origin and 5 m beside it.
    let ground = GroundUnderCover {
        terrain: &hills,
        cover_to_terrain: Mat4::from_translation(Vec3::new(5.0, 3.0, 0.0)),
    };
    let under = |position: Vec3| sample(&hills, position.x + 5.0, position.z);
    let mut cover = GroundCover {
        max_tilt_deg: Degrees(0.0),
        ..square_cover(40.0, 0.5)
    };
    let flattest = 25.0_f32.to_radians().cos();
    let everywhere = place_ground_cover(&cover, Some(&ground));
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
    let placed = place_ground_cover(&cover, Some(&ground));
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
fn an_edited_terrain_makes_only_the_changed_tiles_and_the_cover_on_it_anew() {
    const PATH: &str = "engine://test/hills.terrain";
    let (mut stage, _) = Stage::with_camera();
    let _source = stage.assets.add_made(PATH, hills());
    let collider = Collider {
        shape: ColliderShapeKind::Terrain,
        terrain_asset_path: Some(TerrainPath::new(PATH)),
        ..Collider::default()
    };
    let terrain = stage.spawn("Hills", [0.0; 3], Terrain::default());
    stage.world.insert(terrain, collider);
    let grass = stage.spawn("Grass", [0.0; 3], square_cover(8.0, 0.5));
    stage.world.insert(
        grass,
        MeshComponent {
            mesh_asset_path: Some(MeshPath::new("engine://primitives/box")),
            ..MeshComponent::default()
        },
    );
    stage.tick();

    let first = stage.draw();
    let tile_meshes = |stage: &Stage| {
        let scene_objects = objects_of(&first, terrain).into_iter();
        let meshes = scene_objects.map(|object| {
            let ObjectShape::Cooked(path) = object.shape else {
                panic!("a tile is a cooked mesh");
            };
            let mesh = stage.assets.load_now::<Mesh>(path.text());
            Arc::as_ptr(mesh.get().unwrap())
        });
        meshes.collect::<Vec<_>>()
    };
    let before = tile_meshes(&stage);
    assert_eq!(before.len(), 2);
    let copies = objects_of(&first, grass)[0].copies.unwrap() as usize;
    let heights = first.mesh_copies[copies].copies.iter();
    assert!(heights.clone().any(|copy| copy.position.y.abs() > 0.1));
    let same = stage.draw();
    assert!(Arc::ptr_eq(&same.mesh_copies[0], &first.mesh_copies[0]));

    let mut edited = hills();
    edited.heights[100 * 65 + 30] ^= 0x4000;
    let _edited = stage.assets.add_made(PATH, edited);
    let second = stage.draw();
    let after = tile_meshes(&stage);
    assert_eq!(before[0], after[0]);
    assert_ne!(before[1], after[1]);
    assert!(!Arc::ptr_eq(&second.mesh_copies[0], &first.mesh_copies[0]));
}
