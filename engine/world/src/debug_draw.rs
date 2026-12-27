//! Lines that people see over the picture while they look for a fault.

use std::f32::consts::TAU;

use crate::pool::Open;
use crate::world::Service;
use crate::{Reflect, Resource};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, Vec4, WorldPosition};

/// Which debug lines the viewport draws
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "debug_draw")]
#[allow(clippy::struct_excessive_bools)]
pub struct DebugDrawParams {
    /// RGB axes at the world origin (0,0,0)
    #[field(view_option)]
    pub world_origin_axes: bool,
    /// Physics collider wireframes
    #[field(view_option)]
    pub physics_colliders: bool,
    /// Physics contact points and normals
    #[field(view_option)]
    pub physics_contacts: bool,
    /// Linear velocity vectors of dynamic bodies and characters
    #[field(view_option)]
    pub physics_velocities: bool,
    /// Humanoid skeleton joints, bone sockets and foot IK probes
    #[field(view_option)]
    pub humanoid_skeleton: bool,
    /// Each character's move input, predicted and playing motion matching paths, body offset from the capsule, pinned
    /// feet and foot IK targets
    #[field(view_option)]
    pub locomotion: bool,
    /// Each PlayerStart as the capsule of a character starting there (the default CharacterController size) and an
    /// arrow toward its facing
    #[field(view_option)]
    pub player_starts: bool,
    /// Each scene camera as a preview camera mesh while editing
    #[field(view_option)]
    pub cameras: bool,
}

/// How a shape's lines look: `LineStyle::color(red).over_everything()`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LineStyle {
    pub color: Vec4,
    /// Hidden by what stands in front of it.
    pub depth_test: bool,
    /// `None` stays until `DebugDraw::clear`.
    pub frames: Option<u32>,
}

impl LineStyle {
    pub fn color(color: Vec4) -> Self {
        Self {
            color,
            depth_test: true,
            frames: Some(1),
        }
    }
    #[must_use]
    pub fn over_everything(self) -> Self {
        Self {
            depth_test: false,
            ..self
        }
    }
    #[must_use]
    pub fn for_frames(self, frames: u32) -> Self {
        Self {
            frames: Some(frames),
            ..self
        }
    }
    #[must_use]
    pub fn until_cleared(self) -> Self {
        Self {
            frames: None,
            ..self
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct DebugLine {
    pub start: WorldPosition,
    pub end: WorldPosition,
    pub style: LineStyle,
}

#[derive(Default)]
pub struct DebugDraw {
    lines: Vec<DebugLine>,
    submitted_count: u64,
    pub view_origin: WorldPosition,
}

impl Service for DebugDraw {
    const SERVICE_NAME: &'static str = "DebugDraw";
    type Key = Open;
    type Saved = ();
    fn capture(&self) -> Result<()> {
        Ok(())
    }
    /// The lines were of another time.
    fn restore(&mut self, (): &()) -> Result<()> {
        self.clear();
        Ok(())
    }
}

/// `step` of `count` steps around a circle.
fn angle_at(step: u16, count: u16) -> f32 {
    TAU * f32::from(step) / f32::from(count)
}

impl DebugDraw {
    pub fn lines(&self) -> &[DebugLine] {
        &self.lines
    }

    pub fn line(&mut self, start: WorldPosition, end: WorldPosition, style: LineStyle) {
        self.lines.push(DebugLine { start, end, style });
        self.submitted_count += 1;
    }

    fn line_around(&mut self, center: WorldPosition, from: Vec3, to: Vec3, style: LineStyle) {
        self.line(center.translated(from), center.translated(to), style);
    }

    pub fn wire_box(
        &mut self,
        center: WorldPosition,
        half_extents: Vec3,
        rotation: Quat,
        style: LineStyle,
    ) {
        let corner = |index: usize| {
            let side = |axis: usize| if index >> axis & 1 == 0 { -1.0 } else { 1.0 };
            rotation * (half_extents * Vec3::new(side(0), side(1), side(2)))
        };
        // Along each axis, from every corner on its low side.
        for axis in 0..3 {
            for low in (0..8).filter(|index| index >> axis & 1 == 0) {
                self.line_around(center, corner(low), corner(low | 1 << axis), style);
            }
        }
    }

    pub fn wire_sphere(&mut self, center: WorldPosition, radius_m: f32, style: LineStyle) {
        const SEGMENTS: u16 = 16;
        let on_circle = |step| {
            let (sin, cos) = angle_at(step, SEGMENTS).sin_cos();
            (cos * radius_m, sin * radius_m)
        };
        for step in 0..SEGMENTS {
            let ((a0, b0), (a1, b1)) = (on_circle(step), on_circle(step + 1));
            for (from, to) in [
                (Vec3::new(a0, b0, 0.0), Vec3::new(a1, b1, 0.0)),
                (Vec3::new(a0, 0.0, b0), Vec3::new(a1, 0.0, b1)),
                (Vec3::new(0.0, a0, b0), Vec3::new(0.0, a1, b1)),
            ] {
                self.line_around(center, from, to, style);
            }
        }
    }

    pub fn wire_capsule(
        &mut self,
        center: WorldPosition,
        radius_m: f32,
        cylinder_half_height_m: f32,
        rotation: Quat,
        style: LineStyle,
    ) {
        const RING_SEGMENTS: u16 = 32;
        const SIDES: u16 = 8;
        let side_at = |angle: f32| {
            let (sin, cos) = angle.sin_cos();
            rotation * (Vec3::RIGHT * cos + Vec3::FORWARD * sin)
        };
        let up = rotation * Vec3::UP;
        for outward in [up, -up] {
            let end = outward * cylinder_half_height_m;
            let ring = |step| end + side_at(angle_at(step, RING_SEGMENTS)) * radius_m;
            for step in 0..RING_SEGMENTS {
                self.line_around(center, ring(step), ring(step + 1), style);
            }
            for side in 0..SIDES {
                let side = side_at(angle_at(side, SIDES));
                let arc = |step| {
                    let (sin, cos) = angle_at(step, RING_SEGMENTS).sin_cos();
                    end + (side * cos + outward * sin) * radius_m
                };
                for step in 0..RING_SEGMENTS / 4 {
                    self.line_around(center, arc(step), arc(step + 1), style);
                }
            }
        }
        for side in 0..SIDES {
            let side = side_at(angle_at(side, SIDES)) * radius_m;
            let along = up * cylinder_half_height_m;
            self.line_around(center, side - along, side + along, style);
        }
    }

    pub fn arrow(
        &mut self,
        start: WorldPosition,
        end: WorldPosition,
        head_length_m: f32,
        style: LineStyle,
    ) {
        self.line(start, end, style);
        let shaft = end.offset_from(start).as_vec3();
        if shaft.length() <= 1e-6 {
            return;
        }
        let direction = shaft.normalize();
        let helper = if direction.y.abs() > 0.99 {
            Vec3::RIGHT
        } else {
            Vec3::UP
        };
        let side = direction.cross(helper).normalize() * (head_length_m * 0.4);
        let above = side.cross(direction);
        let head_base = end.translated(-direction * head_length_m);
        for stroke in [side, above, -side, -above] {
            self.line(end, head_base.translated(stroke), style);
        }
    }

    /// X red, Y green, Z blue; the color of `style` is not used.
    pub fn world_axes(&mut self, origin: WorldPosition, axis_length_m: f32, style: LineStyle) {
        for (axis, color) in [
            (Vec3::new(1.0, 0.0, 0.0), Vec4::new(0.98, 0.25, 0.25, 1.0)),
            (Vec3::new(0.0, 1.0, 0.0), Vec4::new(0.25, 0.95, 0.35, 1.0)),
            (Vec3::new(0.0, 0.0, 1.0), Vec4::new(0.30, 0.55, 0.98, 1.0)),
        ] {
            self.line_around(
                origin,
                Vec3::default(),
                axis * axis_length_m,
                LineStyle { color, ..style },
            );
        }
    }

    pub fn end_frame(&mut self) {
        self.lines.retain_mut(|line| {
            line.style.frames = line.style.frames.map(|left| left.saturating_sub(1));
            line.style.frames != Some(0)
        });
    }
    pub fn clear(&mut self) {
        self.lines.clear();
    }

    pub fn inspect(&self) -> Json {
        json_object! {
            "ActiveLineCount": self.lines.len(), "TotalLinesSubmitted": self.submitted_count,
        }
    }
}
