//! The camera of a person who looks around in the Editor.

use std::f32::consts::FRAC_PI_2;

use plana_core::angle::Radians;
use plana_core::input::InputFrame;
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition, pitch_yaw_roll_deg_of};
use plana_core::math::{quat_from_pitch_yaw_roll_deg, yaw_rad_of};
use plana_render::camera::Camera as RenderCamera;
use plana_render::scene::RenderScene;
use plana_world::components::{
    FreeFlyCamera, GlobalTransform, Projection, ProjectionKind, Transform,
};
use plana_world::draw_pose::DrawnCamera;
use plana_world::input::actions::{
    FREE_FLY_CAMERA_INPUT_CONTEXT, InputActionName as _, InputAxisName as _, InputBindingsParams,
};
use plana_world::{InputActions, InputAxes};

use crate::camera::{Viewer, cut_key, render_camera};
use crate::post_process::PostProcess;

/// Private like the axes: a game cannot name what steers the Editor.
#[derive(Clone, Copy, InputActions)]
#[expect(
    clippy::enum_variant_names,
    reason = "the names in input_bindings start with fly_"
)]
enum EditorInputAction {
    FlyDown,
    FlyFast,
    FlyLook,
    FlyUp,
}

#[derive(Clone, Copy, InputAxes)]
enum EditorInputAxis {
    FlyMove,
}

impl EditorInputAction {
    fn is_down(self, bindings: &InputBindingsParams, frame: &InputFrame) -> bool {
        bindings.is_action_down(*FREE_FLY_CAMERA_INPUT_CONTEXT, self.id(), frame)
    }
}

const MIN_FOCUS_RADIUS_M: f32 = 0.1;
const FOCUS_FROM_ABOVE_PITCH_DEG: f32 = -15.0;
const MAX_PITCH_RAD: f32 = 89.0 / 90.0 * FRAC_PI_2;

// As in Unreal's viewport: a wheel step moves a fixed distance, and the fly speed also sets how far a pan goes.
const ZOOM_STEP_M: f32 = 1.0;
const SPEED_PER_WHEEL_STEP: f32 = 1.2;
const SPEED_RANGE: f32 = 10.0;
const PAN_SEC_PER_PIXEL: f32 = 0.00125;

const LEAST_AXIS_VIEW_DISTANCE_M: f32 = 50.0;
const AXIS_ZOOM_PER_WHEEL_STEP: f32 = 1.15;
const AXIS_VIEW_HEIGHTS_M: (f32, f32) = (0.1, 2000.0);

/// How keys and mouse move a flying camera in a frame or tick.
#[derive(Clone, Copy, Debug, Default)]
pub struct FlightInput {
    /// Right and forward.
    steer: Vec2,
    climb: f32,
    look_pixels: Vec2,
    fast: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FlightKeys {
    Always,
    /// Without the button that turns the view the keys are shortcuts of the Editor.
    WhileLooking,
}

impl FlightInput {
    pub fn read(bindings: &InputBindingsParams, frame: &InputFrame, keys: FlightKeys) -> Self {
        let is_down = |action: EditorInputAction| action.is_down(bindings, frame);
        let mut input = Self {
            fast: is_down(EditorInputAction::FlyFast),
            ..Self::default()
        };
        let is_looking = Self::is_looking(bindings, frame);
        if is_looking {
            input.look_pixels = frame.look_delta;
            input.climb = f32::from(is_down(EditorInputAction::FlyUp))
                - f32::from(is_down(EditorInputAction::FlyDown));
        }
        if is_looking || keys == FlightKeys::Always {
            input.steer = bindings.axis_2d(
                *FREE_FLY_CAMERA_INPUT_CONTEXT,
                EditorInputAxis::FlyMove.id(),
                frame,
            );
        }
        input
    }

    pub fn is_looking(bindings: &InputBindingsParams, frame: &InputFrame) -> bool {
        EditorInputAction::FlyLook.is_down(bindings, frame)
    }

    pub fn is_idle(&self) -> bool {
        self.steer == Vec2::ZERO && self.climb == 0.0 && self.look_pixels == Vec2::ZERO
    }

    pub fn fly(&self, pose: &mut Transform, controls: &FreeFlyCamera, delta_sec: f64) {
        if self.look_pixels != Vec2::ZERO {
            let turn_rad = self.look_pixels * controls.look_turn_per_pixel_rad;
            pose.rotation = turned_view(pose.rotation, turn_rad);
        }
        let direction = pose.rotation * Vec3::X * self.steer.x
            + pose.rotation * Vec3::NEG_Z * self.steer.y
            + Vec3::Y * self.climb;
        if direction.dot(direction) > 1.0e-6 {
            let sprint = if self.fast {
                controls.sprint_multiplier
            } else {
                1.0
            };
            let distance_m = controls.move_speed_mps * sprint * delta_sec as f32;
            pose.position = pose.position.translated(direction.normalize() * distance_m);
        }
    }
}

/// Turned right by `turn_rad.x` and down by `turn_rad.y`, upright and never past the zenith.
fn turned_view(view: Quat, turn_rad: Vec2) -> Quat {
    let (forward, right) = (view * Vec3::NEG_Z, view * Vec3::X);
    let looks_straight_up_or_down = Vec2::new(forward.x, forward.z).length() <= 1.0e-3;
    let yaw_rad = if looks_straight_up_or_down {
        (-right.z).atan2(right.x)
    } else {
        yaw_rad_of(forward)
    };
    let pitch_rad = forward.y.clamp(-1.0, 1.0).asin() - turn_rad.y;
    let pitch_rad = pitch_rad.clamp(-MAX_PITCH_RAD, MAX_PITCH_RAD);
    let yaw = Quat::from_axis_angle(Vec3::Y, yaw_rad - turn_rad.x);
    (yaw * Quat::from_axis_angle(Vec3::X, pitch_rad)).normalize()
}

/// How much of the world a perspective view shows from top to bottom at that distance.
fn view_height_m(lens: &Projection, distance_m: f32) -> f32 {
    2.0 * distance_m * (0.5 * Radians::from(lens.fov_y_deg).0).tan()
}

#[derive(Clone, Debug, Default)]
pub struct ViewerCamera {
    pub enabled: bool,
    /// None until it is first drawn: it starts at the camera of the game.
    pub pose: Option<Transform>,
    pub controls: FreeFlyCamera,
    /// Its own lens: what is set on the game camera shows in the game.
    pub lens: Projection,
    pub cut_serial: u32,
    /// How far a view along an axis stands back. It shows things in the same size from anywhere, but nothing behind
    /// it.
    axis_view_distance_m: f32,
}

impl ViewerCamera {
    /// It starts where the camera of the game is.
    pub fn place(&mut self, game_camera: &DrawnCamera) -> &Transform {
        self.pose.get_or_insert_with(|| {
            self.cut_serial = self.cut_serial.wrapping_add(1);
            let mut pose = Transform::default();
            if game_camera.entity.is_some() {
                pose.position = game_camera.pose.position;
                pose.rotation = game_camera.pose.rotation;
            } else {
                pose.position = RenderCamera::default().world_origin;
            }
            pose
        })
    }

    /// `None` until it is placed.
    pub fn render_camera(&self, aspect_ratio: f32) -> Option<RenderCamera> {
        let pose = self.pose.as_ref()?;
        let pose = GlobalTransform {
            position: pose.position,
            rotation: pose.rotation,
            ..GlobalTransform::default()
        };
        Some(render_camera(&pose, &self.lens, aspect_ratio))
    }

    pub(crate) fn show(&self, scene: &mut RenderScene) {
        let Some(camera) = self.render_camera(scene.camera.aspect_ratio) else {
            return;
        };
        scene.camera = camera;
        scene.camera_cut_key = cut_key(Viewer::Editor, self.cut_serial);
        scene.post_process.depth_of_field.enabled = false;
    }

    /// Over the look of the game camera and its volumes: flying about in the Editor blurs nothing.
    pub(crate) fn adjust_look(look: &mut PostProcess) {
        look.motion_blur.enabled = false;
    }

    fn is_along_axis(&self) -> bool {
        self.lens.kind == ProjectionKind::Orthographic
    }

    fn cut_to(&mut self, position: WorldPosition, rotation: Quat) {
        self.pose = Some(Transform {
            position,
            rotation,
            ..Transform::default()
        });
        self.cut_serial = self.cut_serial.wrapping_add(1);
    }

    /// It starts at the camera of the game again, and gives back where it stood.
    pub fn leave(&mut self) -> Option<Transform> {
        self.lens = Projection::default();
        self.pose.take()
    }

    pub fn stand_at(&mut self, position: WorldPosition, rotation: Quat) {
        self.lens = Projection::default();
        self.cut_to(position, rotation);
    }

    /// Backs off along the view until a view of `aspect_ratio` shows the whole sphere.
    pub fn focus(&mut self, center: WorldPosition, radius_m: f32, aspect_ratio: f32) {
        let pose = self.pose.clone().unwrap_or_default();
        let shown_radius_m = radius_m.max(MIN_FOCUS_RADIUS_M);
        let mut rotation = pose.rotation;
        let distance_m = if self.is_along_axis() {
            self.lens.orthographic_height_m = 2.0 * shown_radius_m / aspect_ratio.min(1.0);
            self.axis_view_distance_m = 0.0;
            self.stand_back_along_axis(shown_radius_m)
        } else {
            let half_height_rad = 0.5 * Radians::from(self.lens.fov_y_deg).0;
            let half_width_rad = (half_height_rad.tan() * aspect_ratio).atan();
            if (rotation * Vec3::NEG_Z).y > 0.0 && pose.position.y > center.y {
                // Backing off along a view that looks up would go through the floor the thing stands on.
                let yaw_deg = pitch_yaw_roll_deg_of(rotation).y;
                let from_above = Vec3::new(FOCUS_FROM_ABOVE_PITCH_DEG, yaw_deg, 0.0);
                rotation = quat_from_pitch_yaw_roll_deg(from_above);
            }
            shown_radius_m / half_height_rad.min(half_width_rad).sin()
        };
        if !self.is_along_axis() {
            let seen_m = 2.0 * (distance_m + radius_m);
            self.lens.far_plane_m = Projection::default().far_plane_m.max(seen_m);
        }
        let position = center.translated(rotation * Vec3::Z * distance_m);
        self.cut_to(position, rotation);
    }

    /// How far a view along an axis stands from the middle of what it shows, with nothing of that behind it. No nearer
    /// than before: a zoom to a detail does not cut away what is before it.
    fn stand_back_along_axis(&mut self, shown_radius_m: f32) -> f32 {
        let distance_m = (self.axis_view_distance_m)
            .max(LEAST_AXIS_VIEW_DISTANCE_M)
            .max(self.lens.orthographic_height_m)
            .max(2.0 * shown_radius_m);
        self.axis_view_distance_m = distance_m;
        self.lens.far_plane_m = Projection::default().far_plane_m.max(2.0 * distance_m);
        distance_m
    }

    /// Without perspective, as large as `pivot` was seen before. `radius_m` is the size of what is there.
    pub fn look_along(&mut self, direction: Vec3, pivot: WorldPosition, radius_m: f32) {
        if !self.is_along_axis() {
            let position = self.pose.as_ref().map_or(pivot, |pose| pose.position);
            let distance_m = position.distance_to(pivot).max(1.0) as f32;
            self.lens.orthographic_height_m = view_height_m(&self.lens, distance_m);
            self.lens.kind = ProjectionKind::Orthographic;
        }
        self.axis_view_distance_m = 0.0;
        let distance_m = self.stand_back_along_axis(radius_m);
        let up = if direction.y.abs() > 0.5 {
            Vec3::NEG_Z
        } else {
            Vec3::Y
        };
        let position = pivot.translated(-direction * distance_m);
        let mut pose = Transform {
            position,
            ..Transform::default()
        };
        pose.look_at(pivot, up);
        self.cut_to(position, pose.rotation);
    }

    /// Stands where the perspective view shows the middle as large as the view along an axis did.
    pub fn look_in_perspective(&mut self) {
        if !self.is_along_axis() {
            return;
        }
        let distance_m = self.lens.orthographic_height_m / view_height_m(&self.lens, 1.0);
        self.lens.kind = ProjectionKind::Perspective;
        let pose = self.pose.clone().unwrap_or_default();
        let closer = pose.rotation * Vec3::NEG_Z * (self.axis_view_distance_m - distance_m);
        self.cut_to(pose.position.translated(closer), pose.rotation);
    }

    pub fn zoom(&mut self, wheel_steps: f32) {
        if self.is_along_axis() {
            let (smallest_m, largest_m) = AXIS_VIEW_HEIGHTS_M;
            let zoomed_m =
                self.lens.orthographic_height_m * AXIS_ZOOM_PER_WHEEL_STEP.powf(-wheel_steps);
            self.lens.orthographic_height_m = zoomed_m.clamp(smallest_m, largest_m);
            let before_m = self.axis_view_distance_m;
            let back_m = self.stand_back_along_axis(0.0) - before_m;
            if let Some(pose) = &mut self.pose {
                pose.position = pose.position.translated(pose.rotation * Vec3::Z * back_m);
            }
        } else if let Some(pose) = &mut self.pose {
            let forward = pose.rotation * Vec3::NEG_Z;
            pose.position = (pose.position).translated(forward * (wheel_steps * ZOOM_STEP_M));
        }
    }

    pub fn change_speed(&mut self, wheel_steps: f32) {
        let default_mps = FreeFlyCamera::default().move_speed_mps;
        let speed_mps = &mut self.controls.move_speed_mps;
        *speed_mps = (*speed_mps * SPEED_PER_WHEEL_STEP.powf(wheel_steps))
            .clamp(default_mps / SPEED_RANGE, default_mps * SPEED_RANGE);
    }

    /// Follows the mouse in a view that is `view_height_pixels` high.
    pub fn pan(&mut self, mouse_pixels: Vec2, view_height_pixels: f32) {
        let along_axis = self.is_along_axis();
        let meters_per_pixel = if along_axis {
            self.lens.orthographic_height_m / view_height_pixels.max(1.0)
        } else {
            self.controls.move_speed_mps * PAN_SEC_PER_PIXEL
        };
        let Some(pose) = &mut self.pose else {
            return;
        };
        let up = if along_axis {
            pose.rotation * Vec3::Y
        } else {
            Vec3::Y
        };
        let moved = pose.rotation * Vec3::X * mouse_pixels.x - up * mouse_pixels.y;
        pose.position = pose.position.translated(moved * meters_per_pixel);
    }

    /// `pivot` stays where it is seen.
    pub fn orbit(&mut self, pivot: WorldPosition, mouse_pixels: Vec2) {
        if mouse_pixels == Vec2::ZERO {
            return;
        }
        self.look_in_perspective();
        let Some(pose) = &mut self.pose else {
            return;
        };
        let turn_rad = mouse_pixels * self.controls.look_turn_per_pixel_rad;
        let turned = turned_view(pose.rotation, turn_rad);
        let turn = turned * pose.rotation.inverse();
        let from_pivot = pose.position.offset_from(pivot).as_vec3();
        pose.position = pivot.translated(turn * from_pivot);
        pose.rotation = turned;
    }

    /// Does nothing before the camera is first drawn.
    pub fn fly(&mut self, input: &FlightInput, delta_sec: f64) {
        if self.pose.is_none() || input.is_idle() {
            return;
        }
        if input.look_pixels != Vec2::ZERO {
            self.look_in_perspective();
        }
        if let Some(pose) = &mut self.pose {
            input.fly(pose, &self.controls, delta_sec);
        }
    }
}
