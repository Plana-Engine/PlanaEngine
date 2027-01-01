use plana_asset::builtin_primitives::{
    BOX_MESH_PATH, CHECKER_MATERIAL_PATH, GRID_MATERIAL_PATH, SPHERE_MESH_PATH,
};
use plana_asset::far_mesh::{FarMeshDescription, FarMeshOrder, FarPart};
use plana_asset::format::vertex_flag;
use plana_asset::mesh::Mesh;
use plana_cooker::far_mesh::cook_far_meshes;
use plana_cooker::mesh::{RawMesh, RawVertex};
use plana_core::json::Json;
use plana_core::math::{Mat4, Vec2, Vec3, Vec4};

use crate::{ContentFolder, cook_mesh};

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
fn a_merged_grid_keeps_the_local_origin_and_axis_lengths_of_each_part() {
    let folder = ContentFolder::new();
    let place = Mat4::from_translation(Vec3::X * 17.0)
        * Mat4::from_rotation_y(0.7)
        * Mat4::from_scale(Vec3::new(6.0, 2.0, 4.0));
    let grid = FarPart {
        material: Some(0),
        uv_scale: Vec2::new(0.5, 0.25),
        ..part(0, place)
    };
    let mesh = cook(
        &folder,
        FarMeshDescription {
            allowed_error_m: 0.1,
            meshes: vec![BOX_MESH_PATH.to_owned()],
            materials: vec![GRID_MATERIAL_PATH.to_owned()],
            parts: vec![grid],
        },
    );
    assert_eq!(mesh.material_paths, [CHECKER_MATERIAL_PATH]);
    let top: Vec<_> = mesh
        .vertices
        .iter()
        .filter(|v| v.normal.direction().y > 0.99)
        .collect();
    assert!(top.len() >= 4);
    for vertex in top {
        let uv = Vec2::from(vertex.uv0).abs();
        assert!(uv.abs_diff_eq(Vec2::new(1.5, 0.5), 0.001), "{uv}");
    }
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

fn cook_alone(mesh: &RawMesh, allowed_error_m: f32) -> std::sync::Arc<Mesh> {
    const MODEL: &str = "game://models/house.mesh";
    let folder = ContentFolder::new();
    let file = folder.cooked().join("house.mesh");
    std::fs::create_dir_all(folder.cooked()).unwrap();
    std::fs::write(&file, cook_mesh(mesh).0).unwrap();
    let mut order = order(FarMeshDescription {
        allowed_error_m,
        meshes: vec![MODEL.to_owned()],
        materials: Vec::new(),
        parts: vec![part(0, Mat4::IDENTITY)],
    });
    order.cooked_files = vec![(MODEL.to_owned(), file.to_str().unwrap().to_owned())];
    cook_far_meshes(&order, &folder.cooked()).unwrap();
    folder.load::<Mesh>(KEY)
}

/// A wall of `count` x `count` windows of 1 m, each a hole `depth_m` deep, whose sides have normals and textures of
/// their own.
fn wall_with_windows(count: u32, depth_m: f32) -> RawMesh {
    let (mut vertices, mut indices) = (Vec::new(), Vec::new());
    let mut quad = |corners: [Vec3; 4], normal: Vec3| {
        let base = vertices.len() as u32;
        let along = (corners[1] - corners[0]).normalize();
        let up = normal.cross(along);
        vertices.extend(corners.map(|corner| RawVertex {
            position: corner.to_array(),
            normal: normal.to_array(),
            tangent: along.extend(1.0).to_array(),
            uv0: [corner.dot(along), corner.dot(up)],
        }));
        indices.extend([0, 1, 2, 0, 2, 3].map(|corner| base + corner));
    };
    let grid = [0.0, 1.0, 2.0, 3.0];
    for index in 0..count * count {
        let start = Vec3::new((index % count) as f32, (index / count) as f32, 0.0) * 3.0;
        let at = |x: usize, y: usize, z: f32| start + Vec3::new(grid[x], grid[y], z);
        for (x, y) in (0..9).map(|cell| (cell % 3, cell / 3)) {
            let z = if (x, y) == (1, 1) { -depth_m } else { 0.0 };
            let corners = [
                at(x, y, z),
                at(x + 1, y, z),
                at(x + 1, y + 1, z),
                at(x, y + 1, z),
            ];
            quad(corners, Vec3::Z);
        }
        let rim = [at(1, 1, 0.0), at(2, 1, 0.0), at(2, 2, 0.0), at(1, 2, 0.0)];
        for side in 0..4 {
            let (from, to) = (rim[side], rim[(side + 1) % 4]);
            let back = Vec3::Z * depth_m;
            let inward = Vec3::Z.cross(to - from).normalize();
            quad([from, to, to - back, from - back], inward);
        }
    }
    RawMesh {
        vertices,
        indices,
        ..RawMesh::default()
    }
}

#[test]
fn a_wall_whose_windows_have_sides_of_their_own_gets_coarse_from_afar() {
    let wall = wall_with_windows(6, 0.25);
    let count_at = |allowed_error_m| {
        let mesh = cook_alone(&wall, allowed_error_m);
        let triangles = triangles(&mesh, 0);
        for corners in &triangles {
            let [a, b, c] = corners.map(|corner| Vec3::from(mesh.vertices[corner].position));
            let faces = (b - a).cross(c - a).normalize_or_zero();
            for &corner in corners {
                let normal = mesh.vertices[corner].normal.direction();
                assert!(faces.dot(normal) > 0.49, "{faces} is lit as {normal}");
            }
        }
        triangles.len()
    };
    let [near, far] = [0.1, 1.0].map(count_at);
    assert!(4 * far < near, "{near}, {far}");
}

const BAY_M: Vec2 = Vec2::new(3.2, 3.6);
const PICTURE_M: f32 = 13.0;

fn quad(mesh: &mut RawMesh, to_side: Mat4, corners: [Vec3; 4], uv_size_m: f32) {
    let base = mesh.vertices.len() as u32;
    let normal = (corners[1] - corners[0]).cross(corners[2] - corners[0]);
    let normal = to_side.transform_vector3(normal).normalize();
    mesh.vertices.extend(corners.map(|corner| RawVertex {
        position: to_side.transform_point3(corner).to_array(),
        normal: normal.to_array(),
        uv0: (corner.truncate() / uv_size_m).to_array(),
        ..RawVertex::default()
    }));
    mesh.indices
        .extend([0, 1, 2, 0, 2, 3].map(|corner| base + corner));
}

/// Four walls of so many windows between a foundation and the edge of a roof, which have a picture of their own.
fn house(bays: u32, floors: u32) -> RawMesh {
    let mut house = RawMesh::default();
    let size = Vec2::new(bays as f32, floors as f32) * BAY_M;
    for side in 0..4 {
        let turn = Mat4::from_rotation_y(side as f32 * std::f32::consts::FRAC_PI_2);
        let to_side = turn * Mat4::from_translation(Vec3::new(-0.5 * size.x, 0.0, 0.5 * size.x));
        for bay in 0..bays * floors {
            let start = Vec2::new((bay % bays) as f32, (bay / bays) as f32);
            let at = |x: f32, y: f32, z: f32| ((start + Vec2::new(x, y)) * BAY_M).extend(z);
            let ring = |[x0, x1, y0, y1]: [f32; 4], z: f32| {
                [at(x0, y0, z), at(x1, y0, z), at(x1, y1, z), at(x0, y1, z)]
            };
            let window = [0.18, 0.82, 0.25, 0.85];
            let rings = [
                ring([0.0, 1.0, 0.0, 1.0], 0.0),
                ring(window, 0.0),
                ring(window, -0.25),
            ];
            for [outer, inner] in rings.array_windows() {
                for (from, to) in (0..4).map(|corner| (corner, (corner + 1) % 4)) {
                    let corners = [outer[from], outer[to], inner[to], inner[from]];
                    quad(&mut house, to_side, corners, PICTURE_M);
                }
            }
            quad(&mut house, to_side, rings[2], PICTURE_M);
        }
        for (low, high) in [(-4.0, 0.0), (size.y - 0.3, size.y)] {
            let corners = [(0.0, low), (size.x, low), (size.x, high), (0.0, high)];
            quad(
                &mut house,
                to_side,
                corners.map(|(x, y)| Vec3::new(x, y, 0.0)),
                1.0,
            );
        }
    }
    for (high, turn) in [
        (-4.0, 1.0),
        (0.0, -1.0),
        (size.y - 0.3, 1.0),
        (size.y, -1.0),
    ] {
        let turn = Mat4::from_rotation_x(turn * std::f32::consts::FRAC_PI_2);
        let to_slab = Mat4::from_translation(Vec3::Y * high) * turn;
        let half = 0.5 * size.x;
        let corners = [(-half, -half), (half, -half), (half, half), (-half, half)];
        let corners = corners.map(|(x, y)| Vec3::new(x, y, 0.0));
        quad(&mut house, to_slab, corners, 1.0);
    }
    house
}

#[test]
fn a_far_wall_keeps_its_windows_where_other_sides_share_its_corners() {
    let house = house(6, 8);
    for allowed_error_m in [0.27, 0.54, 1.08, 2.15] {
        let mesh = cook_alone(&house, allowed_error_m);
        for corners in triangles(&mesh, 0) {
            let corners = corners.map(|corner| &mesh.vertices[corner]);
            let [a, b, c] = corners.map(|corner| Vec3::from(corner.position));
            let out = (b - a).cross(c - a).normalize_or_zero();
            let along = Vec3::Y.cross(out.round());
            let is_flat = out.x.abs().max(out.z.abs()) > 0.99;
            let low = a.min(b).min(c).y;
            let is_window_wall = (-0.01..8.0 * BAY_M.y - 0.31).contains(&low);
            if !is_flat || !is_window_wall {
                continue;
            }
            for corner in corners {
                let position = Vec3::from(corner.position);
                let on_wall = Vec2::new(position.dot(along) + 3.0 * BAY_M.x, position.y);
                let uv = PICTURE_M * Vec2::from(corner.uv0);
                assert!(uv.distance(on_wall) < 1.0, "{uv} at {on_wall}");
            }
        }
    }
}
