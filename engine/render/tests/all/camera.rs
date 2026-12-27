use plana_core::math::{Vec2, Vec3, Vec4};
use plana_render::camera::{Camera, Projection};
use plana_render::scene::BuiltinMesh;

use crate::is_near;

fn looking_back(projection: Projection) -> Camera {
    Camera {
        forward: Vec3::new(0.0, 0.0, 1.0),
        projection,
        aspect_ratio: 2.0,
        ..Camera::default()
    }
}

/// Where a place shows in the picture, with its depth.
fn ndc_of(camera: &Camera, place: Vec3) -> Vec3 {
    let clip: Vec4 = camera.camera_relative_view_projection() * place.extend(1.0);
    clip.truncate() / clip.w
}

#[test]
fn view_rays_go_through_the_corners_of_the_picture() {
    let camera = looking_back(Projection::Perspective {
        fov_y_radians: 2.0 * 0.5_f32.atan(),
    });
    let direction = |x, y| camera.view_ray(Vec2::new(x, y)).direction;

    assert!(is_near(direction(0.0, 0.0).z, 1.0, 1e-5));
    let top = direction(0.0, 1.0);
    assert!(is_near(top.y / top.z, 0.5, 1e-5) && is_near(top.x, 0.0, 1e-6));
    let right = direction(1.0, 0.0);
    assert!(is_near(right.x / right.z, -1.0, 1e-5) && is_near(right.length(), 1.0, 1e-5));

    let corner = ndc_of(&camera, direction(1.0, -1.0));
    assert!(is_near(corner.x, 1.0, 1e-5) && is_near(corner.y, -1.0, 1e-5));
}

#[test]
fn orthographic_view_rays_are_parallel_and_start_across_the_picture() {
    let camera = looking_back(Projection::Orthographic { height_m: 10.0 });
    let corner = camera.view_ray(Vec2::splat(1.0));
    assert!(is_near(corner.direction.z, 1.0, 1e-5));
    assert!(is_near(corner.origin_offset.x, -10.0, 1e-4));
    assert!(is_near(corner.origin_offset.y, 5.0, 1e-4));

    let far = ndc_of(&camera, corner.origin_offset + corner.direction * 50.0);
    assert!(is_near(far.x, 1.0, 1e-5) && is_near(far.y, 1.0, 1e-5));
    let shape = camera.view_shape();
    assert_eq!(shape.half_extent_at(1.0), shape.half_extent_at(100.0));
}

#[test]
fn depth_runs_from_0_at_the_near_plane_to_1_at_the_far_one() {
    for projection in [
        Projection::Perspective { fov_y_radians: 1.0 },
        Projection::Orthographic { height_m: 4.0 },
    ] {
        let camera = looking_back(projection);
        for (distance_m, depth) in [(camera.near_plane_m, 0.0), (camera.far_plane_m, 1.0)] {
            let place = Vec3::new(0.0, 0.0, distance_m);
            assert!(
                is_near(ndc_of(&camera, place).z, depth, 1e-4),
                "{projection:?} at {distance_m} m"
            );
        }
    }
}

#[test]
fn a_builtin_mesh_is_found_by_its_path() {
    for mesh in BuiltinMesh::ALL {
        assert_eq!(BuiltinMesh::from_path(mesh.path()), Some(mesh));
    }
    assert_eq!(BuiltinMesh::Ramp.path(), "engine://primitives/ramp");
    assert_eq!(BuiltinMesh::from_path("engine://primitives/torus"), None);
}
