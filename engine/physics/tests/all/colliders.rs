//! Colliders made from meshes, builtin shapes, terrains and the files of surface materials.

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::f32::consts::{FRAC_PI_2, TAU};
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{LodSlice, StaticVertex, SubmeshRecord, TerrainHeader};
use plana_asset::mesh::Mesh;
use plana_asset::terrain::Terrain;
use plana_core::NamedEnum;
use plana_core::asset_path::{MeshPath, TerrainPath};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec2, Vec3};
use plana_physics::components::{Collider, ColliderShapeKind, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::queries::{Raycast, RaycastHit};
use plana_physics::surface::{SurfaceMaterialsParams, SurfaceType};
use plana_world::tuning_file::{load_tuning_file, save_tuning_file};

use crate::bodies::draw;
use crate::{Stage, assert_near, place};

#[derive(Default)]
struct Memory(RefCell<BTreeMap<String, Vec<u8>>>);

impl Files for Memory {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let missing = || Error::new(ErrorCode::NotFound, format!("file not found: '{path}'"));
        self.0.borrow().get(path).cloned().ok_or_else(missing)
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        self.0.borrow_mut().insert(path.to_owned(), text.into());
        Ok(())
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

struct NoFiles;

impl Files for NoFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let message = format!("file not found: '{path}'");
        Err(Error::new(ErrorCode::NotFound, message))
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("no test writes an asset")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

fn stage_with_assets() -> (Stage, Arc<AssetManager>) {
    let assets = Arc::new(AssetManager::new(Arc::new(NoFiles)));
    let stage = Stage::with(PhysicsWorld::new(Some(assets.clone())));
    (stage, assets)
}

fn mesh_of(points: impl IntoIterator<Item = [f32; 3]>, indices: &[u32]) -> Mesh {
    let vertices: Vec<_> = (points.into_iter())
        .map(|position| StaticVertex {
            position,
            ..StaticVertex::default()
        })
        .collect();
    let submesh = SubmeshRecord {
        vertex_count: vertices.len() as u32,
        lods: lods([(0, indices.len() as u32), (0, 0)]),
        ..SubmeshRecord::default()
    };
    Mesh {
        submeshes: vec![submesh],
        vertices,
        indices: indices.to_vec(),
        ..Mesh::default()
    }
}

/// The first index and the count of the two finest levels.
fn lods(levels: [(u32, u32); 2]) -> [LodSlice; plana_asset::format::MAX_MESH_LODS] {
    let mut lods = SubmeshRecord::default().lods;
    for (lod, (first_index, index_count)) in lods.iter_mut().zip(levels) {
        lod.first_index = first_index;
        lod.index_count = index_count;
    }
    lods
}

fn mesh_collider(shape: ColliderShapeKind, path: &str) -> Collider {
    Collider {
        shape,
        mesh_asset_path: Some(MeshPath::from_text(path)),
        ..Collider::default()
    }
}

fn cast(stage: &Stage, origin: [f64; 3], direction: Vec3) -> Option<RaycastHit> {
    let ray = Raycast {
        origin: place(origin),
        direction,
        max_distance_m: 60.0,
        ..Raycast::default()
    };
    stage.physics().raycast_closest(&ray)
}

fn drop_at(stage: &Stage, x: f64, z: f64) -> Option<RaycastHit> {
    cast(stage, [x, 10.0, z], Vec3::NEG_Y)
}

#[test]
fn a_triangle_mesh_is_met_from_both_sides() {
    let (mut stage, assets) = stage_with_assets();
    let corners = [
        [-1.0, -1.0, 0.0],
        [1.0, -1.0, 0.0],
        [1.0, 1.0, 0.0],
        [-1.0, 1.0, 0.0],
    ];
    let quad = mesh_of(corners, &[0, 1, 2, 0, 2, 3]);
    let _quad = assets.add_made("engine://test/quad", quad);
    let wall = mesh_collider(ColliderShapeKind::StaticTriangleMesh, "engine://test/quad");
    let wall = stage.spawn([0.0, 1.0, -4.0], wall);
    stage.step(1);
    let north = Vec3::new(0.0, 0.0, -1.0);
    let hit = cast(&stage, [0.0, 1.0, 0.0], north).unwrap();
    assert_eq!(hit.entity, wall);
    assert_near(hit.distance_m, 4.0, 1e-6);
    let from_behind = Raycast {
        origin: place([0.3, 1.0, -8.0]),
        direction: -north,
        ..Raycast::default()
    };
    let hits = stage.physics().raycast_all(&from_behind);
    assert_eq!(hits.len(), 1);
    assert_eq!(hits[0].entity, wall);
    let closest = stage.physics().raycast_closest(&from_behind);
    assert_eq!(closest.unwrap().entity, wall);
}

#[test]
fn a_triangle_mesh_has_the_finest_level_of_every_submesh() {
    let (mut stage, assets) = stage_with_assets();
    let pit = [
        [-1.0, 0.0, -1.0],
        [-1.0, 0.0, 1.0],
        [1.0, 0.0, 1.0],
        [1.0, 0.0, -1.0],
        [0.0, -1.0, 0.0],
    ];
    let plate = [
        [4.0, 0.0, -1.0],
        [4.0, 0.0, 1.0],
        [6.0, 0.0, 1.0],
        [6.0, 0.0, -1.0],
    ];
    let flat = [0, 1, 2, 0, 2, 3];
    // The pit, its coarse level that is flat, and the plate, which counts its vertices from its own first one.
    let mut indices = vec![0, 1, 4, 1, 2, 4, 2, 3, 4, 3, 0, 4];
    indices.extend([flat, flat].concat());
    let mut mesh = mesh_of(pit.into_iter().chain(plate), &indices);
    let of_pit = SubmeshRecord {
        vertex_count: 5,
        lod_count: 2,
        lods: lods([(0, 12), (12, 6)]),
        ..SubmeshRecord::default()
    };
    let of_plate = SubmeshRecord {
        base_vertex: 5,
        vertex_count: 4,
        lods: lods([(18, 6), (0, 0)]),
        ..SubmeshRecord::default()
    };
    mesh.submeshes = vec![of_pit, of_plate];
    let _mesh = assets.add_made("engine://test/pit_and_plate", mesh);
    let path = "engine://test/pit_and_plate";
    let ground = mesh_collider(ColliderShapeKind::StaticTriangleMesh, path);
    stage.spawn([0.0; 3], ground);
    stage.step(1);
    assert_near(drop_at(&stage, 0.0, 0.1).unwrap().position.y, -0.9, 1e-3);
    assert_near(drop_at(&stage, 5.0, 0.1).unwrap().position.y, 0.0, 1e-3);
}

/// 64 m by 128 m of round hills up to 12 m high.
fn hills() -> Terrain {
    let header = TerrainHeader {
        sample_count_x: 65,
        sample_count_z: 129,
        cell_size_m: 1.0,
        lowest_m: -2.0,
        highest_m: 12.0,
    };
    let share = |x: u32, z: u32| 0.5 + 0.5 * (x as f32 * 0.13).sin() * (z as f32 * 0.09).cos();
    let samples = (0..header.sample_count_z)
        .flat_map(|z| (0..header.sample_count_x).map(move |x| share(x, z)));
    Terrain {
        header,
        layer_weights_rgba8: vec![255; (header.sample_count_x * header.sample_count_z) as usize],
        heights: samples
            .map(|share| (share * 65535.0).round() as u16)
            .collect(),
        ..Terrain::default()
    }
}

#[test]
fn a_terrain_collides_where_it_is_sampled_after_an_edit_as_well() {
    let (mut stage, assets) = stage_with_assets();
    let path = "game://test/hills.terrain.json";
    let ground = Collider {
        shape: ColliderShapeKind::Terrain,
        terrain_asset_path: Some(TerrainPath::from_text(path)),
        ..Collider::default()
    };
    stage.spawn([100.0, 5.0, 0.0], ground);
    let mut hills = hills();
    for _ in 0..2 {
        let _lease = assets.add_made(path, hills.clone());
        stage.step(1);
        for (x, z) in [
            (0.3, 0.8),
            (0.8, 0.3),
            (-31.6, 63.4),
            (17.25, -41.5),
            (-8.1, 12.9),
        ] {
            let expected = hills.sample(Vec2::new(x, z)).unwrap().height_m;
            let origin = [100.0 + f64::from(x), 55.0, z.into()];
            let hit = cast(&stage, origin, Vec3::NEG_Y).unwrap();
            assert_near(50.0 - hit.distance_m, expected.into(), 0.002);
        }
        assert_eq!(cast(&stage, [140.0, 55.0, 0.0], Vec3::NEG_Y), None);
        hills.heights.reverse();
    }
}

#[test]
fn a_body_falls_asleep_on_the_box_for_a_mesh_that_cannot_load_until_it_can() {
    let (mut stage, assets) = stage_with_assets();
    let path = "engine://test/no_such_mesh";
    let floating = RigidBody {
        gravity_scale: 0.0,
        ..RigidBody::default()
    };
    let hull = mesh_collider(ColliderShapeKind::ConvexHull, path);
    let body = stage.spawn_body([0.0; 3], hull, floating);
    stage.step(150);
    assert!(!stage.physics().world().is_body_active(body));
    assert_eq!(drop_at(&stage, 2.5, 0.0), None);
    let corner = |bit: u32, half: f32, index: u32| if index & bit == 0 { -half } else { half };
    let corners = (0..8).map(|i| [corner(1, 3.0, i), corner(2, 0.5, i), corner(4, 0.5, i)]);
    let _wide = assets.add_made(path, mesh_of(corners, &[0, 1, 2]));
    stage.step(1);
    assert!(drop_at(&stage, 2.5, 0.0).is_some());
}

#[test]
fn a_convex_hull_reaches_every_corner_of_a_mesh_with_many_vertices() {
    let (mut stage, assets) = stage_with_assets();
    let ring = (0..1000).map(|index| {
        let (sin, cos) = (index as f32 * 0.1).sin_cos();
        [0.5 * cos, 0.5 * sin, 0.5]
    });
    let tips = [[0.0, 0.0, -0.5], [0.0, 4.0, 0.0]];
    let spike = mesh_of(ring.chain(tips), &[0, 1, 2]);
    let _spike = assets.add_made("engine://test/spike", spike);
    stage.spawn(
        [0.0; 3],
        mesh_collider(ColliderShapeKind::ConvexHull, "engine://test/spike"),
    );
    stage.step(1);
    assert_near(drop_at(&stage, 0.0, 0.0).unwrap().position.y, 4.0, 0.01);
}

#[test]
fn the_hull_of_a_detailed_mesh_keeps_its_size_with_few_corners() {
    let (mut stage, assets) = stage_with_assets();
    // A barrel, wide in the middle, of 60 rings with 90 corners each.
    let corners = (0..60 * 90).map(|index| {
        let height = (index / 90) as f32 / 59.0 * 2.0 - 1.0;
        let (sin, cos) = ((index % 90) as f32 / 90.0 * TAU).sin_cos();
        let radius = 0.7 - 0.2 * height * height;
        [radius * cos, height, radius * sin]
    });
    let _barrel = assets.add_made("engine://test/barrel", mesh_of(corners, &[0, 1, 2]));
    let barrel = mesh_collider(ColliderShapeKind::ConvexHull, "engine://test/barrel");
    let barrel = stage.spawn([0.0; 3], barrel);
    stage.step(1);
    // Three edges for each corner but two.
    let edges = draw(&mut stage).len();
    assert!((100..=3 * 128 - 6).contains(&edges), "{edges}");
    for x in [0.0, 0.25, 0.45] {
        assert_near(drop_at(&stage, x, 0.0).unwrap().position.y, 1.0, 0.03);
    }
    // Standing on its side it is as wide as its middle all round.
    for quarter in [0.0, 0.3, 0.8, 1.4] {
        let onto_side =
            Quat::from_axis_angle(Vec3::X, FRAC_PI_2) * Quat::from_axis_angle(Vec3::Y, quarter);
        stage.edit(barrel, |transform| transform.rotation = onto_side);
        stage.step(1);
        assert_near(drop_at(&stage, 0.0, 0.0).unwrap().position.y, 0.7, 0.03);
    }
}

#[test]
fn a_collider_is_mirrored_with_its_model_by_a_negative_scale() {
    for shape in [
        ColliderShapeKind::StaticTriangleMesh,
        ColliderShapeKind::ConvexHull,
    ] {
        let mut stage = Stage::new();
        let scales = [[1.0, 1.0, 1.0], [-1.0, 1.0, 1.0], [-1.0, 1.0, -1.0]];
        for (x, scale) in [0.0, 20.0, 40.0].into_iter().zip(scales) {
            let ramp = Collider {
                local_offset_m: Vec3::new(0.2, 0.0, 0.1),
                local_rotation: Quat::from_axis_angle(Vec3::Y, 0.5),
                ..mesh_collider(shape, "engine://primitives/ramp")
            };
            let ramp = stage.spawn([x, 0.0, 0.0], ramp);
            stage.edit(ramp, |transform| transform.scale = scale.into());
        }
        stage.step(1);
        let height = |x, z| drop_at(&stage, x, z).unwrap().position.y;
        assert!((height(0.4, -0.1) - height(0.0, 0.3)).abs() > 0.05);
        for (x, z) in [(0.4, -0.1), (0.0, 0.3), (0.2, 0.1)] {
            assert_near(height(20.0 - x, z), height(x, z), 1e-3);
            assert_near(height(40.0 - x, -z), height(x, z), 1e-3);
        }
    }
}

#[test]
fn a_ramp_a_cone_and_a_cylinder_can_be_colliders() {
    let mut stage = Stage::new();
    let mut spawn = |x, shape, path: &str| stage.spawn([x, 0.5, 0.0], mesh_collider(shape, path));
    let hull = ColliderShapeKind::ConvexHull;
    let ramp = spawn(0.0, hull, "engine://primitives/ramp");
    let cone = spawn(10.0, hull, "engine://primitives/cone");
    let triangles = ColliderShapeKind::StaticTriangleMesh;
    let cylinder = spawn(20.0, triangles, "engine://primitives/cylinder");
    stage.edit(ramp, |transform| transform.scale = Vec3::new(2.0, 1.0, 4.0));
    stage.step(1);
    let hit_at = |x, z| drop_at(&stage, x, z).unwrap();
    for z in [-1.0, 0.0, 1.0] {
        let hit = hit_at(0.0, z);
        assert_eq!(hit.entity, ramp);
        assert_near(hit.position.y, 0.5 - z / 4.0, 1e-3);
        assert!(hit.normal.z > 0.1);
    }
    let (tip, side) = (hit_at(10.0, 0.0), hit_at(10.25, 0.0));
    assert_eq!((tip.entity, side.entity), (cone, cone));
    assert_near(tip.position.y, 1.0, 1e-3);
    assert_near(side.position.y, 0.5, 0.02);
    let top = hit_at(20.3, 0.0);
    assert_eq!(top.entity, cylinder);
    assert_near(top.position.y, 1.0, 1e-3);
    assert_eq!(drop_at(&stage, 20.6, 0.0), None);
}

#[test]
fn a_surface_material_file_is_saved_loaded_and_refused_with_bad_content() {
    let (name, path) = ("surface_materials", "engine://tuning/surfaces.json");
    let files = Memory::default();
    let mut saved = Stage::new().world;
    let ice = json_object! {"ice.friction": 0.07};
    saved.patch_tuning(name, &ice).unwrap();
    save_tuning_file(&mut saved, name, &files, path).unwrap();

    let mut loaded = Stage::new().world;
    load_tuning_file(&mut loaded, name, &files, path).unwrap();
    let mut refusal = |values: Json| loaded.patch_tuning(name, &values).unwrap_err();
    let unknown = refusal(json_object! {"lava_friction": 0.1});
    assert!(unknown.message.contains("lava_friction"));
    let bad = refusal(json_object! {"ice.friction": "slippery"});
    assert_eq!(bad.code, ErrorCode::InvalidData);
    assert!(bad.message.contains("ice.friction"));
    refusal(json_object! {"ice.restitution": 2.0});
    let surfaces = loaded.resource::<SurfaceMaterialsParams>().unwrap();
    assert_eq!(surfaces.of(SurfaceType::Ice).friction, 0.07);
    let defaults = SurfaceMaterialsParams::default();
    let asphalt = SurfaceType::Asphalt;
    assert_eq!(surfaces.of(asphalt), defaults.of(asphalt));
}

#[test]
fn every_surface_type_reads_its_own_fields() {
    let mut world = Stage::new().world;
    let value = |index: usize, step: f64| step * (index + 1) as f64;
    let mut patch = Json::object();
    for (index, (name, _)) in SurfaceType::ALL.iter().enumerate() {
        let name = name.to_ascii_lowercase();
        patch.set(&format!("{name}.friction"), value(index, 0.01));
        patch.set(&format!("{name}.restitution"), value(index, 0.02));
        patch.set(&format!("{name}.traction_scale"), value(index, 0.03));
    }
    world.patch_tuning("surface_materials", &patch).unwrap();
    let surfaces = world.resource::<SurfaceMaterialsParams>().unwrap();
    for (index, (_, surface)) in SurfaceType::ALL.iter().enumerate() {
        let material = surfaces.of(*surface);
        assert_near(material.friction.into(), value(index, 0.01), 1e-6);
        assert_near(material.restitution.into(), value(index, 0.02), 1e-6);
        assert_near(material.traction_scale.into(), value(index, 0.03), 1e-6);
    }
}
