//! The move, rotate and scale handles over the selected entity, the same size on screen at any distance.

mod shape;

use std::f64::consts::TAU;

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{DVec3, Quat, Vec2, Vec3, WorldPosition};
use plana_core::ui_draw::UiDrawList;

use self::shape::{AXIS_PIXELS, GizmoShape};
use crate::shape_painter::unit_or;
use crate::viewport_view::{ViewportView, WorldRay};

/// A press that moves less is a click.
const DRAG_START_PIXELS: f32 = 3.0;
/// Seen flatter than this, a ring turns by how far the pointer goes along it.
const FLATTEST_RING: f32 = 0.25;
const SMALLEST_SCALE: f32 = 0.01;
/// Near the horizon a pixel is hundreds of meters, so a drag ends at this many times the camera's distance.
const FARTHEST_DRAG: f64 = 10.0;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum GizmoMode {
    #[default]
    Move,
    Rotate,
    Scale,
}

/// The part of the gizmo under the pointer. The numbers are 0 for X, 1 for Y and 2 for Z.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GizmoHandle {
    Axis(usize),
    /// The plane across an axis: `Plane(0)` moves along Y and Z.
    Plane(usize),
    /// Moves facing the camera, and scales every axis.
    Center,
}

/// What the gizmo moves, in world space.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GizmoPose {
    pub position: WorldPosition,
    pub rotation: Quat,
    pub scale: Vec3,
    /// What a drag multiplied the scale by.
    pub growth: Vec3,
}

impl Default for GizmoPose {
    fn default() -> Self {
        Self {
            position: WorldPosition::default(),
            rotation: Quat::IDENTITY,
            scale: Vec3::splat(1.0),
            growth: Vec3::splat(1.0),
        }
    }
}

/// The steps a drag moves in; 0 moves freely.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct GizmoSnap {
    pub move_m: f32,
    pub rotate: Degrees,
    pub scale: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct GizmoSettings {
    pub mode: GizmoMode,
    /// The handles follow the entity's own axes instead of the world's. Scale always does.
    pub local_axes: bool,
}

impl GizmoPose {
    fn axes(&self, settings: GizmoSettings) -> [Vec3; 3] {
        let world = [Vec3::RIGHT, Vec3::UP, -Vec3::FORWARD];
        if settings.local_axes || settings.mode == GizmoMode::Scale {
            world.map(|axis| self.rotation * axis)
        } else {
            world
        }
    }
}

fn snap_to(value: f64, step: f32) -> f64 {
    if step > 0.0 {
        (value / f64::from(step)).round() * f64::from(step)
    } else {
        value
    }
}

/// Where the ray passes closest to the line through the point, as a distance along the line.
fn find_along_axis(ray: &WorldRay, point: WorldPosition, axis: Vec3) -> Option<f64> {
    let from = ray.origin.offset_from(point);
    let (direction, along) = (ray.direction.as_dvec3(), axis.as_dvec3());
    let facing = along.dot(direction);
    let spread = 1.0 - facing * facing;
    if spread < 1.0e-5 {
        return None;
    }
    let distance = (along.dot(from) - facing * direction.dot(from)) / spread;
    let is_in_front = distance * facing - direction.dot(from) > 0.0;
    is_in_front.then_some(distance)
}

/// Where the ray meets the plane through the point, from the point.
fn find_on_plane(ray: &WorldRay, point: WorldPosition, normal: Vec3) -> Option<DVec3> {
    let from = ray.origin.offset_from(point);
    let (direction, normal) = (ray.direction.as_dvec3(), normal.as_dvec3());
    let facing = normal.dot(direction);
    if facing.abs() < 1.0e-4 {
        return None;
    }
    let distance = -normal.dot(from) / facing;
    (distance > 0.0).then(|| from + direction * distance)
}

/// The angle between two directions around the axis, in the turn nearest to `previous`.
fn find_turn(from: DVec3, to: DVec3, axis: DVec3, previous: f64) -> f64 {
    let angle = from.cross(to).dot(axis).atan2(from.dot(to));
    angle + ((previous - angle) / TAU).round() * TAU
}

pub fn find_handle(
    view: &ViewportView,
    pose: &GizmoPose,
    settings: GizmoSettings,
    pointer: Vec2,
) -> Option<GizmoHandle> {
    GizmoShape::new(view, pose, settings)?.handle_at(settings.mode, pointer)
}

pub fn draw_gizmo(
    list: &mut UiDrawList,
    view: &ViewportView,
    pose: &GizmoPose,
    settings: GizmoSettings,
    lit: Option<GizmoHandle>,
) {
    if let Some(shape) = GizmoShape::new(view, pose, settings) {
        shape.draw(list, view, settings.mode, lit);
    }
}

/// How the pointer turns a ring.
#[derive(Clone, Copy, Debug)]
enum RingDrag {
    /// Around the middle, from the place where it was grabbed.
    Around(DVec3),
    /// Along the edge: a ring seen from its side.
    Along,
}

/// One drag of a handle, from the press to the release.
#[derive(Clone, Debug)]
pub struct GizmoDrag {
    settings: GizmoSettings,
    handle: GizmoHandle,
    start: GizmoPose,
    start_pointer: Vec2,
    ring: RingDrag,
    /// Over whole turns too.
    turned_rad: f64,
    /// The way on screen that turns or grows the entity, one unit long.
    screen_direction: Vec2,
    has_moved: bool,
}

impl GizmoDrag {
    pub fn new(
        view: &ViewportView,
        pose: GizmoPose,
        settings: GizmoSettings,
        handle: GizmoHandle,
        pointer: Vec2,
    ) -> Self {
        let right = Vec2::new(1.0, 0.0);
        let mut drag = Self {
            settings,
            handle,
            start: pose,
            start_pointer: pointer,
            ring: RingDrag::Along,
            turned_rad: 0.0,
            screen_direction: right,
            has_moved: false,
        };
        let Some(shape) = GizmoShape::new(view, &pose, settings) else {
            return drag;
        };
        match (settings.mode, handle) {
            (GizmoMode::Scale, GizmoHandle::Axis(axis) | GizmoHandle::Plane(axis)) => {
                let tip = shape.axis_tips[axis].unwrap_or(shape.center);
                drag.screen_direction = unit_or(tip - shape.center, right);
            }
            (GizmoMode::Rotate, GizmoHandle::Axis(axis) | GizmoHandle::Plane(axis)) => {
                let normal = pose.axes(settings)[axis];
                if normal.dot(view.direction_to(pose.position)).abs() >= FLATTEST_RING
                    && let Some(grabbed) =
                        find_on_plane(&view.ray_through(pointer), pose.position, normal)
                {
                    drag.ring = RingDrag::Around(grabbed);
                }
                if let Some(grab) = shape.nearest_on_ring(axis, pointer) {
                    let radius_m = view.meters_per_pixel_at(pose.position) * AXIS_PIXELS;
                    let grabbed = pose.position.translated(grab.outward * radius_m);
                    let tangent = normal.cross(grab.outward) * (radius_m * 0.1);
                    let ends = [grabbed, grabbed.translated(tangent)];
                    if let [Some(from), Some(to)] = ends.map(|end| view.to_pixels(end)) {
                        drag.screen_direction = unit_or(to - from, right);
                    }
                }
            }
            (GizmoMode::Rotate | GizmoMode::Scale, GizmoHandle::Center) => {
                drag.screen_direction = Vec2::new(1.0, -1.0).normalize();
            }
            (GizmoMode::Move, _) => {}
        }
        drag
    }

    pub fn handle(&self) -> GizmoHandle {
        self.handle
    }

    /// The pose for where the pointer is now, always from the pose the drag began with, so that rounding never adds up.
    /// `None` until the pointer left the spot it pressed, so that a click changes nothing, and where it points at no
    /// place along the handle, such as above the horizon.
    pub fn drag_to(
        &mut self,
        view: &ViewportView,
        pointer: Vec2,
        snap: GizmoSnap,
    ) -> Option<GizmoPose> {
        self.has_moved |= (pointer - self.start_pointer).length() >= DRAG_START_PIXELS;
        if !self.has_moved {
            return None;
        }
        let along_screen = (pointer - self.start_pointer).dot(self.screen_direction) / AXIS_PIXELS;
        match self.settings.mode {
            GizmoMode::Move => self.move_to(view, pointer, snap.move_m),
            GizmoMode::Rotate => self.turn_to(view, pointer, along_screen, snap.rotate),
            GizmoMode::Scale => Some(self.grow_by(along_screen, snap.scale)),
        }
    }

    fn move_to(&self, view: &ViewportView, pointer: Vec2, step_m: f32) -> Option<GizmoPose> {
        let from = self.start.position;
        let rays = [self.start_pointer, pointer].map(|pixels| view.ray_through(pixels));
        let camera_distance_m = from.distance_to(view.camera.world_origin);
        let farthest_m = FARTHEST_DRAG * camera_distance_m.max(1.0);
        let axes = self.start.axes(self.settings);
        let normal = match self.handle {
            GizmoHandle::Axis(axis) => {
                let [start, now] = rays.map(|ray| find_along_axis(&ray, from, axes[axis]));
                let moved_m = (now? - start?).clamp(-farthest_m, farthest_m);
                return Some(GizmoPose {
                    position: from + axes[axis].as_dvec3() * snap_to(moved_m, step_m),
                    ..self.start
                });
            }
            GizmoHandle::Plane(axis) => axes[axis],
            GizmoHandle::Center => view.camera.forward.normalize(),
        };
        let [start, now] = rays.map(|ray| find_on_plane(&ray, from, normal));
        let mut moved_m = now? - start?;
        if moved_m.length() > farthest_m {
            moved_m = moved_m * (farthest_m / moved_m.length());
        }
        let steps = axes.map(|axis| {
            let along = axis.as_dvec3();
            along * snap_to(moved_m.dot(along), step_m)
        });
        Some(GizmoPose {
            position: steps.into_iter().fold(from, |place, step| place + step),
            ..self.start
        })
    }

    fn turn_to(
        &mut self,
        view: &ViewportView,
        pointer: Vec2,
        along_screen: f32,
        step: Degrees,
    ) -> Option<GizmoPose> {
        let (GizmoHandle::Axis(axis) | GizmoHandle::Plane(axis)) = self.handle else {
            return None;
        };
        let axis = self.start.axes(self.settings)[axis];
        self.turned_rad = match self.ring {
            RingDrag::Around(grabbed) => {
                let now = find_on_plane(&view.ray_through(pointer), self.start.position, axis)?;
                find_turn(grabbed, now, axis.as_dvec3(), self.turned_rad)
            }
            RingDrag::Along => f64::from(along_screen),
        };
        let angle_rad = snap_to(self.turned_rad, Radians::from(step).0) as f32;
        let rotation = Quat::from_axis_angle(axis, angle_rad) * self.start.rotation;
        Some(GizmoPose {
            rotation: rotation.normalize(),
            ..self.start
        })
    }

    fn grow_by(&self, along_screen: f32, step: f32) -> GizmoPose {
        let factor = snap_to(f64::from(1.0 + along_screen), step) as f32;
        let factor = factor.max(step).max(SMALLEST_SCALE);
        let mut growth = Vec3::splat(1.0);
        match self.handle {
            GizmoHandle::Axis(axis) | GizmoHandle::Plane(axis) => growth[axis] = factor,
            GizmoHandle::Center => growth = Vec3::splat(factor),
        }
        GizmoPose {
            scale: self.start.scale * growth,
            growth,
            ..self.start
        }
    }
}
