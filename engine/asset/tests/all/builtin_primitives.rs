use std::f64::consts::PI;

use plana_asset::builtin_primitives::{
    BOX_MESH_PATH, BUILTIN_MESH_PATHS, CAPSULE_MESH_PATH, CONE_MESH_PATH, CYLINDER_MESH_PATH,
    PLANE_MESH_PATH, PrimitiveMesh, RAMP_MESH_PATH, SPHERE_MESH_PATH, build_builtin_mesh,
    is_builtin_mesh_path,
};
use plana_core::math::Vec3;

#[track_caller]
fn assert_near(value: f32, expected: f32, margin: f32) {
    assert!(
        (value - expected).abs() <= margin,
        "{value} is not {expected}"
    );
}

fn check_vertices(mesh: &PrimitiveMesh, half_size: Vec3) {
    let first = mesh.vertices[0].position;
    let (mut lowest, mut highest) = (first, first);
    for vertex in &mesh.vertices {
        lowest = lowest.min(vertex.position);
        highest = highest.max(vertex.position);
        assert_near(vertex.normal.length(), 1.0, 1e-4);
        assert!((-1e-5..=3.0 + 1e-5).contains(&vertex.uv.x));
        assert!((-1e-5..=1.0 + 1e-5).contains(&vertex.uv.y));
    }
    let [low, high, half] = [lowest, highest, half_size].map(|value| value.to_array());
    for axis in 0..3 {
        assert_near(low[axis], -half[axis], 1e-5);
        assert_near(high[axis], half[axis], 1e-5);
    }
}

/// Returns the volume inside the triangles and how many have no area.
fn check_triangles(mesh: &PrimitiveMesh) -> (f64, usize) {
    let (mut volume_m3, mut without_area) = (0.0, 0);
    for triangle in mesh.indices.as_chunks::<3>().0 {
        let [a, b, c] = triangle.map(|index| mesh.vertices[index as usize]);
        let face = (b.position - a.position).cross(c.position - a.position);
        if face.length() < 1e-7 {
            without_area += 1;
            continue;
        }
        assert!(
            face.dot(a.normal + b.normal + c.normal) > 0.0,
            "a triangle faces inward"
        );
        volume_m3 += f64::from(a.position.dot(b.position.cross(c.position))) / 6.0;
    }
    (volume_m3, without_area)
}

#[test]
fn builtin_meshes_are_closed_face_outward_and_have_the_size_of_their_colliders() {
    let ball_m3 = 4.0 / 3.0 * PI * 0.125;
    let tube_m3 = PI * 0.25;
    let half = Vec3::splat(0.5);
    let shapes = [
        (BOX_MESH_PATH, half, 1.0),
        (SPHERE_MESH_PATH, half, ball_m3),
        (PLANE_MESH_PATH, Vec3::new(0.5, 0.0, 0.5), 0.0),
        (
            CAPSULE_MESH_PATH,
            Vec3::new(0.5, 1.0, 0.5),
            tube_m3 + ball_m3,
        ),
        (CYLINDER_MESH_PATH, half, tube_m3),
        (CONE_MESH_PATH, half, tube_m3 / 3.0),
        (RAMP_MESH_PATH, half, 0.5),
    ];
    assert_eq!(shapes.map(|(path, ..)| path), BUILTIN_MESH_PATHS);
    for (path, half_size, expected_m3) in shapes {
        assert!(is_builtin_mesh_path(path));
        let mesh = build_builtin_mesh(path).unwrap();
        assert!(!mesh.indices.is_empty() && mesh.indices.len().is_multiple_of(3));
        check_vertices(&mesh, half_size);
        let (volume_m3, without_area) = check_triangles(&mesh);
        assert!(
            (volume_m3 - expected_m3).abs() <= expected_m3 * 0.03,
            "{path}: {volume_m3}"
        );
        assert!(without_area == 0 || path == SPHERE_MESH_PATH, "{path}");
    }
    assert!(!is_builtin_mesh_path("engine://primitives/torus"));
    assert!(build_builtin_mesh("engine://models/pbr_test_kit/pbr_test_kit.gltf/mesh_0").is_none());
}

#[test]
fn the_ramp_rises_toward_minus_z_which_is_forward() {
    let ramp = build_builtin_mesh(RAMP_MESH_PATH).unwrap();
    let slope: Vec<_> = ramp
        .vertices
        .iter()
        .filter(|vertex| vertex.normal.y > 0.5)
        .collect();
    assert_ne!(slope.len(), 0);
    for vertex in slope {
        assert!(vertex.normal.z > 0.5);
        assert_near(vertex.position.y, -vertex.position.z, 1e-5);
    }
}
