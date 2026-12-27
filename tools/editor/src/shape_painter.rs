//! Flat shapes of the Editor's own drawings: the gizmo, color fields and curves.

use plana_core::math::{Vec2, Vec4};
use plana_core::ui_draw::{UiDrawCommand, UiDrawList, UiScissor, UiShape, UiVertex, pack_color};

pub fn unit_or(vector: Vec2, fallback: Vec2) -> Vec2 {
    let length = vector.length();
    if length > 0.001 {
        vector / length
    } else {
        fallback
    }
}

/// Colors are 0xAABBGGRR; straight edges fade out over one pixel.
pub struct ShapePainter<'a> {
    list: &'a mut UiDrawList,
    first_vertex: usize,
}

/// Draws one command of the shapes that `paint` adds, cut at the edges of the scissor.
pub fn paint_shapes(
    list: &mut UiDrawList,
    scissor: UiScissor,
    paint: impl FnOnce(&mut ShapePainter),
) {
    let first_index = list.indices.len();
    let first_vertex = list.vertices.len();
    paint(&mut ShapePainter { list, first_vertex });
    let index_count = list.indices.len() - first_index;
    if index_count > 0 {
        list.commands.push(UiDrawCommand {
            first_index: first_index as u32,
            index_count: index_count as u32,
            vertex_offset: first_vertex as i32,
            scissor,
            texture: 0,
            shape: UiShape::Triangles,
        });
    }
}

impl ShapePainter<'_> {
    fn add_vertex(&mut self, position: Vec2, color: u32) {
        self.list.vertices.push(UiVertex {
            position,
            uv: Vec2::ZERO,
            color,
        });
    }
    fn next_vertex(&self) -> u32 {
        (self.list.vertices.len() - self.first_vertex) as u32
    }

    pub fn add_line(&mut self, from: Vec2, to: Vec2, width: f32, color: u32) {
        let along = unit_or(to - from, Vec2::new(1.0, 0.0));
        let side = Vec2::new(-along.y, along.x) * (width * 0.5);
        self.add_convex(&[from + side, to + side, to - side, from - side], color);
    }

    pub fn add_convex(&mut self, points: &[Vec2], color: u32) {
        let base = self.next_vertex();
        let count = points.len() as u32;
        let sum = points.iter().fold(Vec2::ZERO, |sum, &point| sum + point);
        let middle = sum / count as f32;
        for &point in points {
            self.add_vertex(point, color);
            self.add_vertex(
                point + unit_or(point - middle, Vec2::ZERO),
                color & 0x00FF_FFFF,
            );
        }
        for index in 0..count {
            let inner = base + 2 * index;
            let next = base + 2 * ((index + 1) % count);
            if index >= 2 {
                self.list.indices.extend([base, inner - 2, inner]);
            }
            let edge = [inner, inner + 1, next, next, inner + 1, next + 1];
            self.list.indices.extend(edge);
        }
    }

    pub fn add_square(&mut self, center: Vec2, half_size: f32, color: u32) {
        let corners = [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)];
        let corners = corners.map(|(x, y)| center + Vec2::new(x, y) * half_size);
        self.add_convex(&corners, color);
    }

    /// A box of cells whose corners take the color at their share of the way from the left and from the top.
    pub fn add_grid(
        &mut self,
        min: Vec2,
        max: Vec2,
        [columns, rows]: [u32; 2],
        color_at: impl Fn(Vec2) -> Vec4,
    ) {
        let base = self.next_vertex();
        for row in 0..=rows {
            for column in 0..=columns {
                let share = Vec2::new(column as f32 / columns as f32, row as f32 / rows as f32);
                self.add_vertex(min + (max - min) * share, pack_color(color_at(share)));
            }
        }
        for row in 0..rows {
            for column in 0..columns {
                let corner = base + row * (columns + 1) + column;
                let below = corner + columns + 1;
                let cell = [corner, corner + 1, below + 1, corner, below + 1, below];
                self.list.indices.extend(cell);
            }
        }
    }
}
