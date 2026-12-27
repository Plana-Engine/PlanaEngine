use std::collections::BTreeSet;

use plana_asset::format::{
    LodSlice, MAX_MESH_LODS, MorphDelta, SkinnedVertex, StaticVertex, chunk, vertex_flag,
};
use plana_cooker::mesh::RawMesh;

use crate::{cook_mesh, read_chunk};

const SIDE: u32 = 17;

/// A grid of vertices, `make` gets the column and the row.
fn grid(side: u32, make: impl Fn(f32, f32) -> StaticVertex) -> RawMesh {
    let mut mesh = RawMesh::default();
    for row in 0..side {
        for column in 0..side {
            mesh.vertices.push(make(column as f32, row as f32));
            if row + 1 < side && column + 1 < side {
                let first = row * side + column;
                let corners = [0, side, 1, 1, side, side + 1];
                mesh.indices.extend(corners.map(|corner| first + corner));
            }
        }
    }
    mesh
}

/// A flat square of one meter that the simplifier can reduce to a few triangles.
fn flat_grid() -> RawMesh {
    grid(SIDE, |column, row| {
        let (x, z) = (column / (SIDE - 1) as f32, row / (SIDE - 1) as f32);
        StaticVertex {
            position: [x, 0.0, z],
            uv0: [x, z],
            ..StaticVertex::default()
        }
    })
}

/// Hills across the square.
fn wave(vertex: &StaticVertex, per_meter: f32) -> f32 {
    (vertex.position[0] * per_meter).sin() * (vertex.position[2] * per_meter).sin()
}

fn coarsest_level(mesh: &RawMesh) -> LodSlice {
    let (_, submesh) = cook_mesh(mesh);
    submesh.lods[submesh.lod_count as usize - 1]
}

#[test]
fn the_error_of_a_level_counts_light_and_texture_that_change_on_a_flat_side() {
    let flat = coarsest_level(&flat_grid());
    assert!(flat.index_count as usize <= flat_grid().indices.len() / 8);
    assert!(flat.simplify_error_relative < 0.001);

    let mut rounded = flat_grid();
    for vertex in &mut rounded.vertices {
        let angle = wave(vertex, 12.0);
        vertex.normal = [angle.sin(), angle.cos(), 0.0];
    }
    assert!(coarsest_level(&rounded).simplify_error_relative > 0.01);

    let mut warped = flat_grid();
    for vertex in &mut warped.vertices {
        vertex.uv0[0] += 0.3 * wave(vertex, 12.0);
    }
    assert!(coarsest_level(&warped).simplify_error_relative > 0.01);
}

#[test]
fn every_level_halves_a_mesh_whose_texture_coordinates_all_lie_on_one_point() {
    let mut flat_color = flat_grid();
    // Bent, so that the simplifier has to weigh errors.
    for vertex in &mut flat_color.vertices {
        vertex.position[1] = 0.05 * wave(vertex, 3.0);
        vertex.uv0 = [0.3, 0.7];
    }
    let (_, submesh) = cook_mesh(&flat_color);
    assert_eq!(submesh.lod_count as usize, MAX_MESH_LODS);
    for level in 1..MAX_MESH_LODS {
        let lod = submesh.lods[level];
        assert!(lod.index_count <= submesh.lods[0].index_count >> level);
        assert!(lod.simplify_error_relative < 0.02);
    }
}

#[test]
fn levels_keep_every_vertex_that_a_morph_target_moves() {
    let mut face = flat_grid();
    face.vertex_flags = vertex_flag::HAS_MORPH_TARGETS;
    face.morph_names = vec!["smile".to_owned()];
    face.default_morph_weights = vec![0.0];
    // Four columns of vertices move, so the three columns of squares between them stay whole.
    let moves = |vertex: &StaticVertex| vertex.position[0] > 0.2 && vertex.position[0] < 0.5;
    let delta = |vertex: &StaticVertex| MorphDelta {
        position: [0.0, if moves(vertex) { 0.1 } else { 0.0 }, 0.0],
        ..MorphDelta::default()
    };
    face.morph_deltas = face.vertices.iter().map(delta).collect();
    let coarsest = coarsest_level(&face).index_count;
    assert!(coarsest >= 3 * (SIDE - 1) * 6);
    assert!((coarsest as usize) < face.indices.len());
}

#[test]
fn coarse_levels_of_a_character_use_its_first_vertices() {
    const SIDE: u32 = 33;
    // A bumpy cloth. The joint of each vertex is its row, so a vertex that lost its bones is found.
    let mut cloth = grid(SIDE, |column, row| StaticVertex {
        position: [column, 0.1 * ((row * 7.0 + column * 3.0) % 5.0), row],
        ..StaticVertex::default()
    });
    cloth.vertex_flags = vertex_flag::HAS_SKINNING;
    let skin = |vertex: &StaticVertex| SkinnedVertex {
        joints: [vertex.position[2] as u16, 0, 0, 0],
        ..SkinnedVertex::default()
    };
    cloth.skin_vertices = cloth.vertices.iter().map(skin).collect();
    let (cooked, submesh) = cook_mesh(&cloth);

    let indices: Vec<u32> = read_chunk(&cooked, chunk::INDEX_U32);
    assert!(submesh.lod_count > 1);
    let vertices_of = |level: u32| -> BTreeSet<u32> {
        let lod = submesh.lods[level as usize];
        let first = lod.first_index as usize;
        let used = &indices[first..first + lod.index_count as usize];
        used.iter().copied().collect()
    };
    let finest = vertices_of(0);
    assert_eq!(finest, (0..SIDE * SIDE).collect());
    let coarsest = vertices_of(submesh.lod_count - 1);
    assert!(coarsest.len() < finest.len());
    assert_eq!(coarsest, (0..coarsest.len() as u32).collect());

    let vertices: Vec<StaticVertex> = read_chunk(&cooked, chunk::VERTEX_BASE);
    let skins: Vec<SkinnedVertex> = read_chunk(&cooked, chunk::VERTEX_SKIN);
    assert_eq!(vertices.len(), skins.len());
    for (vertex, skin) in vertices.iter().zip(&skins) {
        assert_eq!(vertex.position[2], f32::from(skin.joints[0]));
    }
}
