use plana_core::math::{DVec3, Mat4, Vec3, Vec4, WorldPosition, look_to_mat4, orthographic};

use crate::camera::Camera;
use crate::settings::EnvironmentSettings;

pub const MAX_SHADOW_CASCADES: usize = 4;

/// The shadow maps of the sun, each over a part of the view farther away than the last.
#[derive(Clone, Debug, PartialEq)]
pub struct ShadowCascades {
    /// Relative to the camera.
    pub view_projections: Vec<Mat4>,
    pub end_distances_m: [f32; MAX_SHADOW_CASCADES],
    pub texels_m: [f32; MAX_SHADOW_CASCADES],
}

impl ShadowCascades {
    pub fn new(
        camera: &Camera,
        to_sun: Vec3,
        environment: &EnvironmentSettings,
        resolution: u32,
    ) -> Self {
        let count = environment.shadow_cascade_count.clamp(1, 4) as usize;
        let near_m = camera.near_plane_m.max(0.05);
        let farthest_m = environment.shadow_max_distance_m.max(near_m + 4.0);
        let far_m = camera.far_plane_m.min(farthest_m);
        let mut end_distances_m = [far_m; MAX_SHADOW_CASCADES];
        for (index, end) in end_distances_m.iter_mut().take(count).enumerate() {
            let share = (index + 1) as f32 / count as f32;
            let logarithmic = near_m * (far_m / near_m).powf(share);
            let uniform = near_m + (far_m - near_m) * share;
            *end = uniform + (logarithmic - uniform) * environment.shadow_cascade_split_blend;
        }

        let light = LightSpace::new(to_sun, camera.world_origin, far_m + 160.0);
        let mut start_m = near_m;
        let mut texels_m = [0.0; MAX_SHADOW_CASCADES];
        let view_projections = end_distances_m[..count]
            .iter()
            .zip(&mut texels_m)
            .map(|(&end_m, texel_m)| {
                let ball = ball_around_slice(camera, start_m, end_m);
                *texel_m = 2.0 * ball.radius_m / resolution.max(1) as f32;
                start_m = end_m;
                light.view_projection(camera, ball, resolution)
            })
            .collect();
        Self {
            view_projections,
            end_distances_m,
            texels_m,
        }
    }
}

/// Holds a part of the view however the camera turns, so that the texels of the map keep their size.
#[derive(Clone, Copy)]
struct Ball {
    depth_m: f32,
    radius_m: f32,
}

fn ball_around_slice(camera: &Camera, start_m: f32, end_m: f32) -> Ball {
    let shape = camera.view_shape();
    let corner_squared = |depth: f32| {
        let half = shape.half_extent_at(depth);
        half.dot(half)
    };
    let near = shape
        .nearest_depth_at_distance(start_m)
        .min(end_m * 0.95)
        .max(0.0);
    let far = end_m;
    let (near_corner, far_corner) = (corner_squared(near), corner_squared(far));
    let length = (far - near).max(1e-3);
    let depth_m = (f32::midpoint(near, far) + (far_corner - near_corner) / (2.0 * length))
        .max(near)
        .min(far);
    let to_near = (depth_m - near) * (depth_m - near) + near_corner;
    let to_far = (far - depth_m) * (far - depth_m) + far_corner;
    let radius = to_near.max(to_far).max(0.0).sqrt().max(0.5);
    Ball {
        depth_m,
        radius_m: (radius * 16.0).ceil() / 16.0,
    }
}

struct LightSpace {
    basis: Mat4,
    camera: DVec3,
    anchored_z: f64,
    half_depth_m: f32,
}

impl LightSpace {
    fn new(to_sun: Vec3, camera_origin: WorldPosition, half_depth_m: f32) -> Self {
        let up = if to_sun.y.abs() < 0.98 {
            Vec3::Y
        } else {
            Vec3::NEG_Z * -1.0
        };
        let basis = look_to_mat4(to_sun, to_sun * -1.0, up);
        let camera = turn(&basis, camera_origin.offset_from(WorldPosition::default()));
        Self {
            basis,
            anchored_z: (camera.z / 64.0 + 0.5).floor() * 64.0,
            camera,
            half_depth_m,
        }
    }

    /// Moves only by whole texels of the world, or the edges of the shadows would crawl while the camera moves.
    fn view_projection(&self, camera: &Camera, ball: Ball, resolution: u32) -> Mat4 {
        let ahead = camera.forward.normalize().as_dvec3() * f64::from(ball.depth_m);
        let center = self.camera + turn(&self.basis, ahead);
        let texel_m = 2.0 * f64::from(ball.radius_m) / f64::from(resolution.max(1));
        let snap = |value: f64| (value / texel_m + 0.5).floor() * texel_m;
        let snapped = DVec3::new(snap(center.x), snap(center.y), self.anchored_z);
        let from_camera = (snapped - self.camera).as_vec3();
        let mut view = self.basis;
        view.w_axis = Vec4::new(-from_camera.x, -from_camera.y, -from_camera.z, 1.0);
        let (radius, depth) = (ball.radius_m, self.half_depth_m);
        orthographic(-radius, radius, -radius, radius, -depth, depth) * view
    }
}

fn turn(basis: &Mat4, v: DVec3) -> DVec3 {
    let axis = |c: usize| basis.col(c).truncate().as_dvec3();
    axis(0) * v.x + axis(1) * v.y + axis(2) * v.z
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_first_cascade_ends_nearer_the_more_the_split_is_logarithmic() {
        let first_end_m = |shadow_cascade_split_blend| {
            let environment = EnvironmentSettings {
                shadow_cascade_split_blend,
                ..EnvironmentSettings::default()
            };
            let cascades = ShadowCascades::new(&Camera::default(), Vec3::Y, &environment, 2048);
            cascades.end_distances_m[0]
        };
        assert!(first_end_m(1.0) < first_end_m(0.0) * 0.5);
    }

    #[test]
    fn a_farther_cascade_has_larger_texels() {
        let environment = EnvironmentSettings::default();
        let cascades = ShadowCascades::new(&Camera::default(), Vec3::Y, &environment, 2048);
        assert!(cascades.texels_m[0] > 0.0);
        assert!(cascades.texels_m.is_sorted());
    }
}
