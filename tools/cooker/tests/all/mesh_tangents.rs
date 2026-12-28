use plana_asset::format::{OctahedralTangent, StaticVertex};
use plana_asset::mesh::Mesh;
use plana_cooker::mesh::{RawMesh, RawVertex, Submesh};
use plana_core::math::Vec3;

use crate::{assert_near, cook_mesh};

fn ground_vertex([x, z]: [f32; 2], uv0: [f32; 2]) -> RawVertex {
    RawVertex {
        position: [x, 0.0, z],
        uv0,
        ..RawVertex::default()
    }
}

fn cook_without_tangents(mut mesh: RawMesh) -> Vec<StaticVertex> {
    mesh.submeshes = vec![Submesh {
        index_count: mesh.indices.len() as u32,
        needs_tangents: true,
        ..Submesh::default()
    }];
    Mesh::read("", &cook_mesh(&mesh).0).unwrap().vertices
}

/// Two triangles that share only the vertex at the origin, the texture of the second turned.
fn bowtie(turn_degrees: f32) -> RawMesh {
    let (sin, cos) = turn_degrees.to_radians().sin_cos();
    let turned = |[x, y]: [f32; 2]| ground_vertex([x, y], [x * cos - y * sin, x * sin + y * cos]);
    RawMesh {
        vertices: vec![
            ground_vertex([0.0, 0.0], [0.0, 0.0]),
            ground_vertex([0.0, 1.0], [0.0, 1.0]),
            ground_vertex([1.0, 0.0], [1.0, 0.0]),
            turned([0.0, -1.0]),
            turned([-1.0, 0.0]),
        ],
        indices: vec![0, 1, 2, 0, 3, 4],
        ..RawMesh::default()
    }
}

#[test]
fn where_a_texture_is_mirrored_each_side_gets_a_tangent_of_its_own() {
    let vertices = cook_without_tangents(RawMesh {
        vertices: vec![
            ground_vertex([0.0, 0.0], [0.0, 0.0]),
            ground_vertex([0.0, 1.0], [0.0, 1.0]),
            ground_vertex([1.0, 0.0], [1.0, 0.0]),
            ground_vertex([-1.0, 0.0], [1.0, 0.0]),
        ],
        indices: vec![0, 1, 2, 0, 3, 1],
        ..RawMesh::default()
    });
    assert_eq!(vertices.len(), 6);
    let count = |tangent: [f32; 4]| {
        let tangent = OctahedralTangent::new(tangent);
        let same = vertices.iter().filter(|vertex| vertex.tangent == tangent);
        same.count()
    };
    // On +X the texture's right is +X and its up is -Z.
    assert_eq!(count([1.0, 0.0, 0.0, 1.0]), 3);
    assert_eq!(count([-1.0, 0.0, 0.0, -1.0]), 3);
}

#[test]
fn a_vertex_is_split_for_tangents_only_where_the_texture_turns_enough_to_see() {
    assert_eq!(cook_without_tangents(bowtie(2.0)).len(), 5);
    assert_eq!(cook_without_tangents(bowtie(20.0)).len(), 6);
}

#[test]
fn a_vertex_without_a_normal_still_gets_a_unit_tangent() {
    let mut mesh = bowtie(0.0);
    for vertex in &mut mesh.vertices {
        vertex.normal = [0.0; 3];
    }
    for vertex in cook_without_tangents(mesh) {
        let [x, y, z, side] = vertex.tangent.direction_and_side();
        assert_near(Vec3::new(x, y, z).length(), 1.0, 1e-4);
        assert_eq!(side.abs(), 1.0);
    }
}
