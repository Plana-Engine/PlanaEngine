//! Colliders made from meshes, builtin shapes, terrains and the files of surface materials.

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{LodSlice, StaticVertex, SubmeshRecord};
use plana_asset::mesh::{Mesh, MeshCollision};
use plana_core::NamedEnum;
use plana_core::asset_path::MeshPath;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec2, Vec3};
use plana_physics::components::{
    BodyMotionKind, Collider, ColliderShapeKind, CollisionMessage, RigidBody,
};
use plana_physics::physics_world::PhysicsWorld;
use plana_physics::queries::{Raycast, RaycastHit};
use plana_physics::surface::{SurfaceMaterialsParams, SurfaceType};
use plana_world::tuning_file::{load_tuning_file, save_tuning_file};

use crate::terrain::{grid_mesh, hill_m};
use crate::{Stage, assert_near, place};

#[derive(Default)]
struct Memory(RefCell<BTreeMap<String, Vec<u8>>>);

impl Files for Memory {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let missing = || Error::not_found(format!("file not found: '{path}'"));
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

pub struct NoFiles;

impl Files for NoFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let message = format!("file not found: '{path}'");
        Err(Error::not_found(message))
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("no test writes an asset")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

pub fn stage_with_assets() -> (Stage, Arc<AssetManager>) {
    let assets = Arc::new(AssetManager::new(Arc::new(NoFiles)));
    let stage = Stage::with(PhysicsWorld::new(Some(assets.clone())));
    (stage, assets)
}

pub fn mesh_of(points: impl IntoIterator<Item = [f32; 3]>, indices: &[u32]) -> Mesh {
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

pub fn mesh_collider(path: &str) -> Collider {
    Collider {
        shape: ColliderShapeKind::Mesh,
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
    let wall = mesh_collider("engine://test/quad");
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
    let ground = mesh_collider(path);
    stage.spawn([0.0; 3], ground);
    stage.step(1);
    assert_near(drop_at(&stage, 0.0, 0.1).unwrap().position.y, -0.9, 1e-3);
    assert_near(drop_at(&stage, 5.0, 0.1).unwrap().position.y, 0.0, 1e-3);
}

#[test]
fn a_terrain_collides_where_it_is_drawn_after_an_edit_as_well() {
    let (mut stage, assets) = stage_with_assets();
    let path = "game://test/hills.terrain.json";
    let ground = mesh_collider(path);
    stage.spawn([100.0, 5.0, 0.0], ground);
    let heights: [fn(f32, f32) -> f32; 2] = [hill_m, |x, z| hill_m(-x, -z) - 1.0];
    for height_m in heights {
        let hills = grid_mesh(-32..32, -64..64, height_m);
        let _lease = assets.add_made(path, hills.clone());
        stage.step(1);
        for (x, z) in [
            (0.3, 0.8),
            (0.8, 0.3),
            (-31.6, 63.4),
            (17.25, -41.5),
            (-8.1, 12.9),
        ] {
            let expected = hills.ground_at(Vec2::new(x, z)).next().unwrap().height_m;
            assert_near(expected.into(), height_m(x, z).into(), 0.02);
            let origin = [100.0 + f64::from(x), 55.0, z.into()];
            let hit = cast(&stage, origin, Vec3::NEG_Y).unwrap();
            assert_near(50.0 - hit.distance_m, expected.into(), 0.002);
        }
        assert_eq!(cast(&stage, [140.0, 55.0, 0.0], Vec3::NEG_Y), None);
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
    let hull = mesh_collider(path);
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
    let mut spike = mesh_of(ring.chain(tips), &[0, 1, 2]);
    let corners = spike.vertices.iter().map(|vertex| vertex.position.into());
    spike.collision = Some(MeshCollision {
        hulls: vec![corners.collect()],
        needs_triangles: false,
    });
    let _spike = assets.add_made("engine://test/spike", spike);
    stage.spawn([0.0; 3], mesh_collider("engine://test/spike"));
    stage.step(1);
    assert_near(drop_at(&stage, 0.0, 0.0).unwrap().position.y, 4.0, 0.01);
}

#[test]
fn bodies_share_the_shape_of_a_mesh_that_was_made_ahead() {
    let (mut stage, assets) = stage_with_assets();
    let collider = mesh_collider("engine://primitives/ramp");
    let ahead = stage
        .physics()
        .world()
        .mesh_shapes(&collider, BodyMotionKind::Static, Vec3::ONE);
    assert_eq!(ahead.len(), 1);
    ahead[0].make(Some(&assets));
    for x in [0.0, 20.0] {
        stage.spawn([x, 0.0, 0.0], collider.clone());
    }
    stage.step(1);
    assert_eq!(Arc::strong_count(&ahead[0]), 3);
    assert!(drop_at(&stage, 20.0, 0.0).is_some());
}

#[test]
fn a_collider_is_mirrored_with_its_model_by_a_negative_scale() {
    let mut stage = Stage::new();
    let scales = [[1.0, 1.0, 1.0], [-1.0, 1.0, 1.0], [-1.0, 1.0, -1.0]];
    for (x, scale) in [0.0, 20.0, 40.0].into_iter().zip(scales) {
        let ramp = Collider {
            local_offset_m: Vec3::new(0.2, 0.0, 0.1),
            local_rotation: Quat::from_axis_angle(Vec3::Y, 0.5),
            ..mesh_collider("engine://primitives/ramp")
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

#[test]
fn a_ramp_a_cone_and_a_cylinder_can_be_colliders() {
    let mut stage = Stage::new();
    let mut spawn = |x, path: &str| stage.spawn([x, 0.5, 0.0], mesh_collider(path));
    let ramp = spawn(0.0, "engine://primitives/ramp");
    let cone = spawn(10.0, "engine://primitives/cone");
    let cylinder = spawn(20.0, "engine://primitives/cylinder");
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

/// Two blocks of 1 m with their middles this far apart, as the cooker divides a table into its legs.
pub fn two_blocks(apart_m: f32) -> Mesh {
    let block = |x: f32| -> Vec<Vec3> {
        let corner = |bit: u32, index: u32| if index & bit == 0 { -0.5 } else { 0.5 };
        let corners = 0..8;
        corners
            .map(|i| Vec3::new(x + corner(1, i), corner(2, i), corner(4, i)))
            .collect()
    };
    let hulls = vec![block(-0.5 * apart_m), block(0.5 * apart_m)];
    let mut mesh = mesh_of(hulls.concat().iter().map(Vec3::to_array), &[0, 1, 2]);
    mesh.collision = Some(MeshCollision {
        hulls,
        needs_triangles: false,
    });
    mesh
}

#[test]
fn a_mesh_of_several_hulls_is_one_body() {
    let (mut stage, assets) = stage_with_assets();
    let path = "engine://test/two_blocks";
    let _mesh = assets.add_made(path, two_blocks(2.0));
    let floor = Collider {
        half_extents_m: Vec3::new(20.0, 0.5, 20.0),
        ..Collider::default()
    };
    stage.spawn([0.0, -0.5, 0.0], floor);
    let heavy = RigidBody {
        mass_kg: 60.0,
        ..RigidBody::default()
    };
    let blocks = stage.spawn_body([0.0, 0.6, 0.0], mesh_collider(path), heavy);
    stage.step(1);
    // Whatever is asked of it answers once, and nothing is in the gap.
    let through_both = Raycast {
        origin: place([-5.0, 0.6, 0.0]),
        direction: Vec3::X,
        ..Raycast::default()
    };
    let hits = stage.physics().raycast_all(&through_both);
    assert_eq!(hits.len(), 1);
    assert_eq!(hits[0].entity, blocks);
    assert_near(hits[0].distance_m, 3.5, 1e-3);
    assert_ne!(drop_at(&stage, 0.0, 0.0).unwrap().entity, blocks);
    let bounds: Vec<_> = (stage.physics().world().body_bounds(blocks)).collect();
    assert_eq!(bounds.len(), 1);
    assert_near(bounds[0].half_extents_m.x.into(), 1.5, 1e-3);

    let mut landings = Vec::new();
    for _ in 0..60 {
        stage.step(1);
        landings.extend(stage.world.messages::<CollisionMessage>().iter().cloned());
    }
    assert_eq!(landings.len(), 1, "{landings:?}");
    // The impulse that stops all of its mass, which two parts share.
    let expected = f64::from(60.0 * landings[0].relative_speed_mps);
    assert_near(landings[0].normal_impulse_ns.into(), expected, 0.5);
    assert_near(stage.position(blocks).y, 0.5, 0.02);

    stage.world.get_mut::<RigidBody>(blocks).unwrap().mass_kg = 5.0;
    stage.edit(blocks, |transform| transform.scale = Vec3::splat(2.0));
    stage.step(1);
    let before = stage.physics().world().linear_velocity(blocks);
    (stage.world.resource_mut::<PhysicsWorld>().unwrap()).add_impulse(blocks, Vec3::X * 10.0);
    let pushed = stage.physics().world().linear_velocity(blocks) - before;
    assert_near(pushed.x.into(), 2.0, 1e-3);
}

/// A mesh with one hull.
fn with_hull(corners: Vec<Vec3>) -> Mesh {
    let mut mesh = mesh_of(corners.iter().map(Vec3::to_array), &[0, 1, 2]);
    mesh.collision = Some(MeshCollision {
        hulls: vec![corners],
        needs_triangles: false,
    });
    mesh
}

#[test]
fn a_hull_that_is_a_box_stands_where_its_corners_are() {
    let (mut stage, assets) = stage_with_assets();
    let half = Vec3::new(1.0, 0.5, 2.0);
    let turn = Quat::from_rotation_z(0.4);
    let corners = |cut: f32| -> Vec<Vec3> {
        let corner = |number: usize| {
            let side = |axis: usize| [-half[axis], half[axis]][number >> axis & 1];
            let lower = if number == 7 { cut } else { 0.0 };
            Vec3::new(3.0, 0.0, 0.0) + turn * Vec3::new(side(0), side(1) - lower, side(2))
        };
        (0..8).map(corner).collect()
    };
    let _tilted = assets.add_made("engine://test/tilted", with_hull(corners(0.0)));
    let _cut = assets.add_made("engine://test/cut", with_hull(corners(0.3)));
    // Stretched along X it is no box any more.
    let scales = [
        [1.0, 1.0, 1.0],
        [-1.0, 1.0, 1.0],
        [2.0, 1.0, 1.0],
        [2.0, 2.0, 2.0],
    ];
    let place = |number: usize| 30.0 * number as f64;
    for (number, scale) in scales.into_iter().enumerate() {
        let tilted = mesh_collider("engine://test/tilted");
        let tilted = stage.spawn([place(number), 0.0, 0.0], tilted);
        stage.edit(tilted, |transform| transform.scale = scale.into());
    }
    stage.spawn([place(4), 0.0, 0.0], mesh_collider("engine://test/cut"));
    stage.step(1);
    let top = 0.5 / 0.4_f64.cos();
    for (number, [x, y, z]) in scales.into_iter().enumerate() {
        let [x, y, z] = [x, y, z].map(f64::from);
        let at = |along: f64, z| drop_at(&stage, place(number) + x * (3.0 + along), z);
        let (middle, right) = (at(0.0, 0.0).unwrap(), at(0.4, 1.9 * z).unwrap());
        assert_near(middle.position.y, top * y, 1e-3);
        let rise = 0.4 * 0.4_f64.tan();
        assert_near(right.position.y, (top + rise) * y, 1e-3);
        assert_eq!(at(0.0, 2.1 * z), None);
    }
    let cut = drop_at(&stage, place(4) + 3.6, 1.9).unwrap();
    assert!(cut.position.y < top + 0.6 * 0.4_f64.tan() - 0.1);
}
