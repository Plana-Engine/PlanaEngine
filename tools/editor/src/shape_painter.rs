//! Simple shapes for a `UiDrawing`.

use plana_core::math::{Vec2, Vec4};
use plana_core::ui_draw::{UiVertex, pack_color};
use plana_ui::UiDrawing;

pub(crate) struct ShapePainter<'a>(&'a mut UiDrawing);

pub(crate) fn paint_shapes(size_pixels: Vec2, paint: impl FnOnce(&mut ShapePainter)) -> UiDrawing {
    let mut drawing = UiDrawing {
        size_pixels,
        vertices: Vec::new(),
        indices: Vec::new(),
    };
    paint(&mut ShapePainter(&mut drawing));
    drawing
}

pub(crate) fn unit_or(vector: Vec2, fallback: Vec2) -> Vec2 {
    let length = vector.length();
    if length > 0.001 {
        vector / length
    } else {
        fallback
    }
}

impl ShapePainter<'_> {
    pub fn add_line(&mut self, from: Vec2, to: Vec2, width: f32, color: u32) {
        let along = unit_or(to - from, Vec2::new(1.0, 0.0));
        let side = Vec2::new(-along.y, along.x) * (width * 0.5);
        self.add_convex(&[from + side, to + side, to - side, from - side], color);
    }
    pub fn add_convex(&mut self, points: &[Vec2], color: u32) {
        let drawing = &mut *self.0;
        let base = drawing.vertices.len() as u32;
        let count = points.len() as u32;
        let sum = points.iter().fold(Vec2::ZERO, |sum, point| sum + *point);
        let middle = sum / count.max(1) as f32;
        for &point in points {
            let outward = unit_or(point - middle, Vec2::ZERO);
            for (position, color) in [(point, color), (point + outward, color & 0x00FF_FFFF)] {
                drawing.vertices.push(UiVertex {
                    position,
                    uv: Vec2::ZERO,
                    color,
                });
            }
        }
        for index in 0..count {
            let inner = base + 2 * index;
            let next = base + 2 * ((index + 1) % count);
            if index >= 2 {
                drawing.indices.extend([base, inner - 2, inner]);
            }
            drawing
                .indices
                .extend([inner, inner + 1, next, next, inner + 1, next + 1]);
        }
    }
    pub fn add_square(&mut self, center: Vec2, half: f32, color: u32) {
        let corners = [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)];
        self.add_convex(
            &corners.map(|(x, y)| center + Vec2::new(x, y) * half),
            color,
        );
    }
    pub fn add_grid(
        &mut self,
        min: Vec2,
        max: Vec2,
        columns: u32,
        rows: u32,
        color_at: impl Fn(f32, f32) -> Vec4,
    ) {
        let drawing = &mut *self.0;
        let base = drawing.vertices.len() as u32;
        for row in 0..=rows {
            for column in 0..=columns {
                let share = Vec2::new(column as f32 / columns as f32, row as f32 / rows as f32);
                drawing.vertices.push(UiVertex {
                    position: min + (max - min) * share,
                    uv: Vec2::ZERO,
                    color: pack_color(color_at(share.x, share.y)),
                });
            }
        }
        for row in 0..rows {
            for column in 0..columns {
                let corner = base + row * (columns + 1) + column;
                let below = corner + columns + 1;
                drawing
                    .indices
                    .extend([corner, corner + 1, below + 1, corner, below + 1, below]);
            }
        }
    }
}
