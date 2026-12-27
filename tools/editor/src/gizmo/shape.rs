//! The places of the gizmo's handles on screen. Drawing and picking both read them, so what is seen is what is grabbed.

use std::f32::consts::TAU;

use plana_core::math::{Vec2, Vec3, mix};
use plana_core::ui_draw::UiDrawList;

use super::{GizmoHandle, GizmoMode, GizmoPose, GizmoSettings};
use crate::shape_painter::{ShapePainter, unit_or};
use crate::viewport_view::ViewportView;

pub const AXIS_PIXELS: f32 = 90.0;
/// Where a plane's square begins and ends, in lengths of an axis.
const PLANE_NEAR: f32 = 0.28;
const PLANE_FAR: f32 = 0.50;
const GRAB_PIXELS: f32 = 8.0;
const CENTER_PIXELS: f32 = 10.0;
const LINE_PIXELS: f32 = 3.0;
const TIP_PIXELS: f32 = 12.0;
/// An axis that points at the camera, or a plane seen from its edge, cannot be dragged.
const SHORTEST_AXIS_PIXELS: f32 = 12.0;
const EDGE_ON_PLANE: f32 = 0.15;
const RING_SEGMENTS: u16 = 64;

// 0xAABBGGRR.
const AXIS_COLORS: [u32; 3] = [0xFF4A_4AED, 0xFF45_C06F, 0xFFF0_8A3A];
const CENTER_COLOR: u32 = 0xFFE6_E6E6;
const LIT_COLOR: u32 = 0xFF35_D2FF;
const PLANE_ALPHA: u32 = 0x70FF_FFFF;

#[derive(Clone, Copy)]
struct RingPoint {
    pixels: Vec2,
    outward: Vec3,
}

/// The nearest place on a ring.
#[derive(Clone, Copy)]
pub struct RingGrab {
    distance_pixels: f32,
    /// From the middle of the ring, one meter long.
    pub outward: Vec3,
}

pub struct GizmoShape {
    pub center: Vec2,
    pub axis_tips: [Option<Vec2>; 3],
    planes: [Option<[Vec2; 4]>; 3],
    /// The parts of each rotation ring that face the camera.
    rings: [Vec<[RingPoint; 2]>; 3],
}

/// How far along the segment its point nearest to `point` is, 0 to 1.
fn nearest_on_segment(point: Vec2, [from, to]: [Vec2; 2]) -> f32 {
    let along = to - from;
    let length_squared = along.dot(along);
    if length_squared > 0.0 {
        ((point - from).dot(along) / length_squared).clamp(0.0, 1.0)
    } else {
        0.0
    }
}

fn distance_to_segment(point: Vec2, [from, to]: [Vec2; 2]) -> f32 {
    (point - mix(from, to, nearest_on_segment(point, [from, to]))).length()
}

fn is_inside_quad(point: Vec2, quad: &[Vec2; 4]) -> bool {
    let sides: [f32; 4] = std::array::from_fn(|index| {
        let edge = quad[(index + 1) % 4] - quad[index];
        let to_point = point - quad[index];
        edge.x * to_point.y - edge.y * to_point.x
    });
    sides.iter().any(|&side| side > 0.0) != sides.iter().any(|&side| side < 0.0)
}

fn ring_around(
    view: &ViewportView,
    pose: &GizmoPose,
    [u, v]: [Vec3; 2],
    radius_m: f32,
) -> Vec<[RingPoint; 2]> {
    let toward = view.direction_to(pose.position);
    let points: Vec<_> = (0..=RING_SEGMENTS)
        .map(|index| {
            let angle = TAU * f32::from(index) / f32::from(RING_SEGMENTS);
            let outward = u * angle.cos() + v * angle.sin();
            let pixels = view.to_pixels(pose.position.translated(outward * radius_m))?;
            (outward.dot(toward) <= 0.02).then_some(RingPoint { pixels, outward })
        })
        .collect();
    let pairs = points.windows(2);
    pairs
        .filter_map(|pair| Some([pair[0]?, pair[1]?]))
        .collect()
}

impl GizmoShape {
    /// `None` while the entity is behind the camera.
    pub fn new(view: &ViewportView, pose: &GizmoPose, settings: GizmoSettings) -> Option<Self> {
        let center = view.to_pixels(pose.position)?;
        let axes = pose.axes(settings);
        let length_m = view.meters_per_pixel_at(pose.position) * AXIS_PIXELS;
        let toward = view.direction_to(pose.position);
        let mut shape = Self {
            center,
            axis_tips: [None; 3],
            planes: [None; 3],
            rings: Default::default(),
        };
        for axis in 0..3 {
            let across = [axes[(axis + 1) % 3], axes[(axis + 2) % 3]];
            if settings.mode == GizmoMode::Rotate {
                shape.rings[axis] = ring_around(view, pose, across, length_m);
                continue;
            }
            shape.axis_tips[axis] = view
                .to_pixels(pose.position.translated(axes[axis] * length_m))
                .filter(|&tip| (tip - center).length() >= SHORTEST_AXIS_PIXELS);
            if settings.mode == GizmoMode::Move && axes[axis].dot(toward).abs() >= EDGE_ON_PLANE {
                let [u, v] = across.map(|direction| direction * length_m);
                let corner = |along_u, along_v| {
                    view.to_pixels(pose.position.translated(u * along_u + v * along_v))
                };
                shape.planes[axis] = (|| {
                    Some([
                        corner(PLANE_NEAR, PLANE_NEAR)?,
                        corner(PLANE_FAR, PLANE_NEAR)?,
                        corner(PLANE_FAR, PLANE_FAR)?,
                        corner(PLANE_NEAR, PLANE_FAR)?,
                    ])
                })();
            }
        }
        Some(shape)
    }

    pub fn nearest_on_ring(&self, axis: usize, pointer: Vec2) -> Option<RingGrab> {
        let grabs = self.rings[axis].iter().map(|&[from, to]| {
            let segment = [from.pixels, to.pixels];
            let along = nearest_on_segment(pointer, segment);
            RingGrab {
                distance_pixels: distance_to_segment(pointer, segment),
                outward: mix(from.outward, to.outward, along).normalize(),
            }
        });
        grabs.min_by(|a, b| a.distance_pixels.total_cmp(&b.distance_pixels))
    }

    pub fn handle_at(&self, mode: GizmoMode, pointer: Vec2) -> Option<GizmoHandle> {
        if mode != GizmoMode::Rotate && (pointer - self.center).length() <= CENTER_PIXELS {
            return Some(GizmoHandle::Center);
        }
        let distance_to_axis = |axis: usize| match self.axis_tips[axis] {
            Some(tip) => {
                let along = unit_or(tip - self.center, Vec2::new(1.0, 0.0));
                let end = tip + along * TIP_PIXELS;
                Some(distance_to_segment(pointer, [self.center, end]))
            }
            None => Some(self.nearest_on_ring(axis, pointer)?.distance_pixels),
        };
        let nearest = (0..3)
            .filter_map(|axis| Some((axis, distance_to_axis(axis)?)))
            .filter(|&(_, distance)| distance < GRAB_PIXELS)
            .min_by(|(_, a), (_, b)| a.total_cmp(b));
        if let Some((axis, _)) = nearest {
            return Some(GizmoHandle::Axis(axis));
        }
        (0..3)
            .find(|&axis| self.planes[axis].is_some_and(|quad| is_inside_quad(pointer, &quad)))
            .map(GizmoHandle::Plane)
    }

    pub fn draw(
        &self,
        list: &mut UiDrawList,
        view: &ViewportView,
        mode: GizmoMode,
        lit: Option<GizmoHandle>,
    ) {
        let color_of = |handle, color| {
            if lit == Some(handle) {
                LIT_COLOR
            } else {
                color
            }
        };
        view.paint(list, |painter| {
            for (axis, plane) in self.planes.iter().enumerate() {
                if let Some(corners) = plane {
                    let color = color_of(GizmoHandle::Plane(axis), AXIS_COLORS[axis]);
                    painter.add_convex(corners, color & PLANE_ALPHA);
                }
            }
            for (axis, tip) in self.axis_tips.iter().enumerate() {
                let color = color_of(GizmoHandle::Axis(axis), AXIS_COLORS[axis]);
                for [from, to] in &self.rings[axis] {
                    painter.add_line(from.pixels, to.pixels, LINE_PIXELS, color);
                }
                if let Some(tip) = *tip {
                    draw_axis(painter, [self.center, tip], mode, color);
                }
            }
            if mode != GizmoMode::Rotate {
                let color = color_of(GizmoHandle::Center, CENTER_COLOR);
                painter.add_square(self.center, CENTER_PIXELS * 0.5, color);
            }
        });
    }
}

fn draw_axis(painter: &mut ShapePainter, [center, tip]: [Vec2; 2], mode: GizmoMode, color: u32) {
    let along = unit_or(tip - center, Vec2::new(1.0, 0.0));
    painter.add_line(center + along * CENTER_PIXELS, tip, LINE_PIXELS, color);
    if mode == GizmoMode::Scale {
        painter.add_square(tip, TIP_PIXELS * 0.45, color);
    } else {
        let side = Vec2::new(-along.y, along.x) * (TIP_PIXELS * 0.5);
        let base = tip - along * (TIP_PIXELS * 0.5);
        painter.add_convex(&[tip + along * TIP_PIXELS, base + side, base - side], color);
    }
}
