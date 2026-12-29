use plana_asset::builtin_primitives::{BOX_MESH_PATH, SPHERE_MESH_PATH};
use plana_asset::far_mesh::{FarMeshDescription, FarMeshOrder, FarPart};
use plana_asset::format::vertex_flag;
use plana_asset::mesh::Mesh;
use plana_cooker::far_mesh::cook_far_meshes;
use plana_core::json::Json;
use plana_core::math::{Mat4, Vec2, Vec3, Vec4};

use crate::ContentFolder;

const KEY: &str = "game://scenes/town.scene.json/far/1";
const STONE: &str = "game://materials/stone.material.json";

fn part(mesh: u32, place: Mat4) -> FarPart {
    FarPart {
        mesh,
        material: None,
        tint: Vec4::ONE,
        uv_scale: Vec2::ONE,
        to_far_mesh: place,
    }
}

fn order(description: FarMeshDescription) -> FarMeshOrder {
    FarMeshOrder {
        key_start: "game://scenes/town.scene.json/far/".to_owned(),
        all_keys: vec![KEY.to_owned()],
        cooked_files: Vec::new(),
        wanted: vec![(KEY.to_owned(), description)],
    }
}

fn cook(folder: &ContentFolder, description: FarMeshDescription) -> Mesh {
    cook_far_meshes(&order(description), &folder.cooked()).unwrap();
    let mesh = folder.load::<Mesh>(KEY);
    Mesh::clone(&mesh)
}

/// The corners of the triangles of the finest level.
fn triangles(mesh: &Mesh, submesh: usize) -> Vec<[usize; 3]> {
    let submesh = &mesh.submeshes[submesh];
    let level = submesh.lods[0];
    let first = level.first_index as usize;
    let indices = &mesh.indices[first..first + level.index_count as usize];
    let corner = |index: u32| (submesh.base_vertex + index) as usize;
    let triangles = indices.as_chunks::<3>().0.iter();
    triangles.map(|corners| corners.map(corner)).collect()
}

#[test]
fn things_become_one_mesh_with_a_submesh_for_each_material() {
    let folder = ContentFolder::new();
    let red = Vec4::new(1.0, 0.0, 0.0, 1.0);
    let mirrored = Mat4::from_translation(Vec3::new(20.0, 0.0, 0.0))
        * Mat4::from_scale(Vec3::new(-2.0, 1.0, 1.0));
    let of_stone = FarPart {
        material: Some(0),
        tint: red,
        uv_scale: Vec2::splat(3.0),
        ..part(0, mirrored)
    };
    let mesh = cook(
        &folder,
        FarMeshDescription {
            allowed_error_m: 0.1,
            meshes: vec![BOX_MESH_PATH.to_owned()],
            materials: vec![STONE.to_owned()],
            parts: vec![part(0, Mat4::from_translation(Vec3::Y)), of_stone],
        },
    );
    assert_eq!(mesh.material_paths, ["", STONE]);
    assert_eq!(mesh.header.bounds_min, [-0.5, -0.5, -0.5]);
    assert_eq!(mesh.header.bounds_max, [21.0, 1.5, 0.5]);
    assert_ne!(mesh.header.vertex_flags & vertex_flag::HAS_COLOR0, 0);
    for submesh in 0..2 {
        let triangles = triangles(&mesh, submesh);
        assert_eq!(triangles.len(), 12);
        for corners in triangles {
            let [a, b, c] = corners.map(|corner| Vec3::from(mesh.vertices[corner].position));
            let faces = (b - a).cross(c - a).normalize();
            let normal = mesh.vertices[corners[0]].normal.direction();
            // As the builtin box has them, also for the mirrored one.
            assert!(faces.dot(normal) > 0.99, "{faces} {normal}");
            let middle = if submesh == 0 {
                Vec3::Y
            } else {
                Vec3::X * 20.0
            };
            assert!(normal.dot((a + b + c) / 3.0 - middle) > 0.0);
            let color = if submesh == 0 {
                0xffff_ffff
            } else {
                0xff00_00ff
            };
            assert_eq!(mesh.extra_vertices[corners[0]].color0_rgba8, color);
        }
    }
    let uv_reach = |submesh| {
        let corners = triangles(&mesh, submesh).into_iter().flatten();
        let uvs = corners.map(|corner| mesh.vertices[corner].uv0[0]);
        uvs.fold(0.0, f32::max)
    };
    assert_eq!(uv_reach(0), 1.0);
    assert_eq!(uv_reach(1), 3.0);
}

#[test]
fn a_surface_strays_no_further_than_allowed_and_small_things_go() {
    let balls = |allowed_error_m| {
        let large = part(0, Mat4::from_scale(Vec3::splat(20.0)));
        let small = Mat4::from_translation(Vec3::X * 40.0) * Mat4::from_scale(Vec3::splat(0.05));
        FarMeshDescription {
            allowed_error_m,
            meshes: vec![SPHERE_MESH_PATH.to_owned()],
            materials: Vec::new(),
            parts: vec![large, part(0, small)],
        }
    };
    let fine = cook(&ContentFolder::new(), balls(0.001));
    let coarse = cook(&ContentFolder::new(), balls(1.0));
    let count = |mesh: &Mesh| triangles(mesh, 0).len();
    assert!(
        count(&coarse) * 2 < count(&fine),
        "{} {}",
        count(&coarse),
        count(&fine)
    );
    assert!(fine.header.bounds_max[0] > 40.0);
    assert!(coarse.header.bounds_max[0] < 11.0);
    for corners in triangles(&coarse, 0) {
        let corners = corners.map(|corner| Vec3::from(coarse.vertices[corner].position));
        let middle = (corners[0] + corners[1] + corners[2]) / 3.0;
        assert!((middle.length() - 10.0).abs() < 1.5, "{middle}");
    }
}

#[test]
fn an_order_survives_its_json_and_old_meshes_of_the_level_leave_the_manifest() {
    let folder = ContentFolder::new();
    let description = FarMeshDescription {
        allowed_error_m: 0.1,
        meshes: vec![BOX_MESH_PATH.to_owned()],
        materials: vec![STONE.to_owned()],
        parts: vec![FarPart {
            material: Some(0),
            ..part(0, Mat4::from_rotation_y(0.3))
        }],
    };
    let mut order = order(description);
    order.cooked_files = vec![("a".to_owned(), "b".to_owned())];
    let text = order.to_json().to_compact_text();
    let read = FarMeshOrder::parse(&Json::parse(text.as_bytes()).unwrap()).unwrap();
    assert_eq!(read, order);

    order.cooked_files.clear();
    cook_far_meshes(&order, &folder.cooked()).unwrap();
    let is_listed = |key: &str| folder.manifest()["assets"].contains(key);
    assert!(is_listed(KEY));
    let next = KEY.replace("/1", "/2");
    order.all_keys = vec![next.clone()];
    order.wanted[0].0.clone_from(&next);
    cook_far_meshes(&order, &folder.cooked()).unwrap();
    assert!(is_listed(&next) && !is_listed(KEY));
}
