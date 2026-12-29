use std::path::PathBuf;

use plana_asset::fracture::{Fracture, FractureMaterial};
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;

use crate::{ContentFolder, assert_fails, assert_near, quad, triangles_model};

const SIZE_M: Vec3 = Vec3::new(2.0, 1.0, 0.3);

/// Its triangles look outward.
fn write_box(folder: &ContentFolder, sidecar: &Json) -> PathBuf {
    let corner = |x: f32, y: f32, z: f32| Vec3::new(x, y, z) * SIZE_M;
    let sides = [
        [(0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)],
        [(1, 0, 0), (0, 0, 0), (0, 1, 0), (1, 1, 0)],
        [(1, 0, 1), (1, 0, 0), (1, 1, 0), (1, 1, 1)],
        [(0, 0, 0), (0, 0, 1), (0, 1, 1), (0, 1, 0)],
        [(0, 1, 1), (1, 1, 1), (1, 1, 0), (0, 1, 0)],
        [(0, 0, 0), (1, 0, 0), (1, 0, 1), (0, 0, 1)],
    ];
    let corners: Vec<Vec3> = sides
        .iter()
        .flat_map(|side| quad(side.map(|(x, y, z)| corner(x as f32, y as f32, z as f32))))
        .collect();
    folder.write("box.glb.cook.json", sidecar.to_compact_text());
    folder.write("box.glb", triangles_model(&corners))
}

fn broken_box(folder: &ContentFolder, material: &str) -> Fracture {
    let sidecar = json_object! {"fracture": json_object! {"material": material}};
    let model = write_box(folder, &sidecar);
    folder.cook_model(&model, "engine://box.glb");
    (*folder.load::<Fracture>("engine://box.glb/fracture")).clone()
}

#[test]
fn the_pieces_of_a_wall_fill_it_and_hold_together() {
    let folder = ContentFolder::new();
    let fracture = broken_box(&folder, "Stone");
    assert_eq!(fracture.material, FractureMaterial::Stone);
    assert!(fracture.piece_count() >= 8, "{}", fracture.piece_count());

    let volume: f32 = fracture.pieces().map(|piece| piece.volume_m3).sum();
    let whole = SIZE_M.element_product();
    assert_near(volume, whole, whole * 0.03);

    let mut reached = vec![0];
    let mut next = 0;
    while let Some(&piece) = reached.get(next) {
        for bond in &fracture.bonds {
            let [a, b] = bond.pieces;
            for (from, to) in [(a, b), (b, a)] {
                if from == piece && !reached.contains(&to) {
                    reached.push(to);
                }
            }
        }
        next += 1;
    }
    assert_eq!(reached.len(), fracture.piece_count());
}

#[test]
fn the_pieces_show_the_old_surface_outside_and_broken_stone_inside() {
    let folder = ContentFolder::new();
    let fracture = broken_box(&folder, "Stone");
    let inside = "engine://box.glb/mat_inside";
    let maps = folder.load::<Material>(inside).textures.clone();
    assert!(
        maps.iter()
            .all(|(_, map)| map.starts_with("engine://materials/fracture/stone.glb/"))
    );
    for path in fracture.mesh_paths() {
        let mesh = folder.load::<Mesh>(path);
        assert!(
            mesh.material_paths
                .iter()
                .any(|material| material == inside)
        );
    }
}

/// Scenes name the model or its only mesh.
#[test]
fn the_only_mesh_of_a_model_breaks_like_the_model() {
    let folder = ContentFolder::new();
    let model = broken_box(&folder, "Glass");
    let mesh = folder.load::<Fracture>("engine://box.glb/mesh_0/fracture");
    assert_eq!(mesh.mesh_paths(), model.mesh_paths());
}

#[test]
fn cooking_again_gives_the_same_pieces() {
    let [first, second] = [ContentFolder::new(), ContentFolder::new()]
        .map(|folder| broken_box(&folder, "Wood").content_hash);
    assert_eq!(first, second);
}

#[test]
fn a_fracture_with_wrong_values_is_refused() {
    let folder = ContentFolder::new();
    for (rule, problem) in [
        (json_object! {"material": "Cheese"}, "material"),
        (json_object! {"wall_thickness_m": 0.03}, "material"),
        (
            json_object! {"material": "Metal", "wall_thickness_m": 0.0},
            "must be more than 0",
        ),
    ] {
        let model = write_box(&folder, &json_object! {"fracture": rule});
        assert_fails(folder.try_cook_model(&model, "engine://box.glb"), problem);
    }
}
