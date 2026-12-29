use plana_core::math::{DVec3, Mat4, Vec3, Vec4, WorldPosition, look_to_mat4, orthographic};

use crate::camera::Camera;
use crate::settings::EnvironmentSettings;

pub const MAX_SHADOW_CASCADES: usize = 4;
/// From here on the shadows of grass and reeds are kept for a few frames: they are many triangles, and so far away
/// nobody sees that they sway a little late.
pub const FIRST_FAR_CASCADE: usize = 2;
const PLANTS_KEPT_FRAMES: u64 = 8;

/// The shadow maps of the sun, each over a part of the view farther away than the last.
#[derive(Clone, Debug, PartialEq)]
pub struct ShadowCascades {
    /// Relative to the camera.
    pub view_projections: Vec<Mat4>,
    pub end_distances_m: [f32; MAX_SHADOW_CASCADES],
    /// Whether the kept map of the plants is made anew in this frame.
    pub draws_far_plants: [bool; MAX_SHADOW_CASCADES],
}

/// Where the kept maps of the plants lie, as long as there are plants.
pub type KeptPlaces = [Option<KeptPlace>; MAX_SHADOW_CASCADES];

#[derive(Clone, Copy, Debug)]
pub struct KeptPlace {
    to_sun: Vec3,
    /// In the space of the light.
    center: DVec3,
    radius_m: f32,
    half_depth_m: f32,
}

impl ShadowCascades {
    pub fn new(
        camera: &Camera,
        to_sun: Vec3,
        environment: &EnvironmentSettings,
        resolution: u32,
        mut kept: Option<(&mut KeptPlaces, u64)>,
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
        let mut draws_far_plants = [false; MAX_SHADOW_CASCADES];
        let view_projections = end_distances_m[..count]
            .iter()
            .enumerate()
            .map(|(index, &end_m)| {
                let ball = ball_around_slice(camera, start_m, end_m);
                start_m = end_m;
                if let Some((places, frame)) = &mut kept
                    && index >= FIRST_FAR_CASCADE
                {
                    // The maps take turns.
                    let shift = PLANTS_KEPT_FRAMES / 2 * (index % 2) as u64;
                    if (*frame + shift).is_multiple_of(PLANTS_KEPT_FRAMES) {
                        places[index] = None;
                    }
                    let old = places[index];
                    let sun = old.map_or(to_sun, |place| place.sun_near(to_sun));
                    let light = LightSpace::new(sun, camera.world_origin, light.half_depth_m);
                    let wanted = light.place(camera, ball, resolution);
                    let still_serves = old.filter(|place| place.serves(&wanted));
                    draws_far_plants[index] = still_serves.is_none();
                    let place = still_serves.unwrap_or(wanted);
                    places[index] = Some(place);
                    return light.view_projection(place.center, place.radius_m);
                }
                let center = light.center(camera, ball, ball.radius_m, resolution);
                light.view_projection(center, ball.radius_m)
            })
            .collect();
        Self {
            view_projections,
            end_distances_m,
            draws_far_plants,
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

impl KeptPlace {
    /// How much wider the map is than the view needs, so that it still serves when the camera has moved.
    const MARGIN: f32 = 1.15;

    /// The sun that the map was drawn with, unless it is too far aside by now. By day the sun moves all the time.
    fn sun_near(&self, to_sun: Vec3) -> Vec3 {
        const UNSEEN: f32 = 5e-4;
        if (self.to_sun - to_sun).length() < UNSEEN {
            self.to_sun
        } else {
            to_sun
        }
    }

    fn serves(&self, wanted: &Self) -> bool {
        let off_m = (wanted.center - self.center).truncate().length() as f32;
        self.to_sun == wanted.to_sun
            && self.radius_m == wanted.radius_m
            && self.half_depth_m == wanted.half_depth_m
            && self.center.z == wanted.center.z
            && off_m <= self.radius_m * (1.0 - 1.0 / Self::MARGIN)
    }
}

struct LightSpace {
    to_sun: Vec3,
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
            to_sun,
            basis,
            anchored_z: (camera.z / 64.0 + 0.5).floor() * 64.0,
            camera,
            half_depth_m,
        }
    }

    /// Moves only by whole texels of the world, or the edges of the shadows would crawl while the camera moves.
    fn center(&self, camera: &Camera, ball: Ball, radius_m: f32, resolution: u32) -> DVec3 {
        let ahead = camera.forward.normalize().as_dvec3() * f64::from(ball.depth_m);
        let center = self.camera + turn(&self.basis, ahead);
        let texel_m = 2.0 * f64::from(radius_m) / f64::from(resolution.max(1));
        let snap = |value: f64| (value / texel_m + 0.5).floor() * texel_m;
        DVec3::new(snap(center.x), snap(center.y), self.anchored_z)
    }

    fn place(&self, camera: &Camera, ball: Ball, resolution: u32) -> KeptPlace {
        let radius_m = ball.radius_m * KeptPlace::MARGIN;
        KeptPlace {
            to_sun: self.to_sun,
            center: self.center(camera, ball, radius_m, resolution),
            radius_m,
            half_depth_m: self.half_depth_m,
        }
    }

    fn view_projection(&self, center: DVec3, radius: f32) -> Mat4 {
        let from_camera = (center - self.camera).as_vec3();
        let mut view = self.basis;
        view.w_axis = Vec4::new(-from_camera.x, -from_camera.y, -from_camera.z, 1.0);
        let depth = self.half_depth_m;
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
            let cascades =
                ShadowCascades::new(&Camera::default(), Vec3::Y, &environment, 2048, None);
            cascades.end_distances_m[0]
        };
        assert!(first_end_m(1.0) < first_end_m(0.0) * 0.5);
    }

    #[test]
    fn far_plants_are_drawn_anew_in_turns_and_when_the_camera_leaves_their_map() {
        let mut places = KeptPlaces::default();
        let mut camera = Camera::default();
        let mut draws = |camera: &Camera, frame| {
            let environment = EnvironmentSettings::default();
            let kept = Some((&mut places, frame));
            ShadowCascades::new(camera, Vec3::Y, &environment, 2048, kept).draws_far_plants
        };
        assert_eq!(draws(&camera, 1), [false, false, true, true]);
        let drawn: Vec<_> = (2..=17).map(|frame| draws(&camera, frame)).collect();
        let count = |cascade: usize| drawn.iter().filter(|drawn| drawn[cascade]).count();
        assert_eq!([0, 1, 2, 3].map(count), [0, 0, 2, 2]);
        assert!(!drawn.contains(&[false, false, true, true]));

        camera.world_origin.x += 100.0;
        assert_eq!(draws(&camera, 18), [false, false, true, true]);
    }
}
