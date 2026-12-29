//! What the renderer draws for the UI: triangles, and the shapes that each group of them stands for.

use bytemuck::{Pod, Zeroable};

use crate::angle::Radians;
use crate::math::{Vec2, Vec4};

pub const NO_TEXTURE: u32 = u32::MAX;

/// Red in the lowest byte; the channels are 0 to 1 on the screen's scale.
pub fn pack_color(color: Vec4) -> u32 {
    u32::from_le_bytes(
        color
            .to_array()
            .map(|value| (value.clamp(0.0, 1.0) * 255.0).round() as u8),
    )
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct UiVertex {
    pub position: Vec2,
    pub uv: Vec2,
    pub color: u32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub enum UiShape {
    #[default]
    Triangles,
    Rect(UiRect),
    Video {
        rect: UiRect,
        chroma_blue_texture: u32,
        chroma_red_texture: u32,
    },
    SdfText {
        grow_pixels: f32,
    },
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiRect {
    pub min: Vec2,
    pub size: Vec2,
    pub corner_radii: Vec4,
    pub border_width: f32,
    pub border_color: u32,
    pub gradient_direction: Vec2,
    pub gradient_end_color: u32,
    pub rotation: Radians,
    /// The share of the rect that shows, as a clock hand sweeps it from `radial_start`.
    pub radial_fraction: f32,
    pub radial_start: Radians,
}
impl Default for UiRect {
    fn default() -> Self {
        Self {
            min: Vec2::ZERO,
            size: Vec2::ZERO,
            corner_radii: Vec4::ZERO,
            border_width: 0.0,
            border_color: 0,
            gradient_direction: Vec2::ZERO,
            gradient_end_color: 0,
            rotation: Radians(0.0),
            radial_fraction: 1.0,
            radial_start: Radians(0.0),
        }
    }
}

/// Scales and turns about `pivot`, and lands it on `pivot_position`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiTransform {
    pub pivot: Vec2,
    pub pivot_position: Vec2,
    pub scale: Vec2,
    pub rotation: Radians,
}
impl Default for UiTransform {
    fn default() -> Self {
        Self {
            pivot: Vec2::ZERO,
            pivot_position: Vec2::ZERO,
            scale: Vec2::splat(1.0),
            rotation: Radians(0.0),
        }
    }
}
impl UiTransform {
    fn changes_nothing(&self) -> bool {
        self.rotation.0 == 0.0
            && self.scale == Vec2::splat(1.0)
            && self.pivot == self.pivot_position
    }
    fn placer(self) -> impl Fn(Vec2) -> Vec2 {
        let (sin, cos) = self.rotation.0.sin_cos();
        let changes_nothing = self.changes_nothing();
        move |point| {
            if changes_nothing {
                return point;
            }
            let scaled = self.scale * (point - self.pivot);
            self.pivot_position
                + Vec2::new(
                    scaled.x * cos - scaled.y * sin,
                    scaled.x * sin + scaled.y * cos,
                )
        }
    }
    pub fn apply(&self, point: Vec2) -> Vec2 {
        self.placer()(point)
    }
    /// Where a point was before. What is scaled to nothing has no such place, and the result is then no number.
    pub fn apply_inverse(&self, point: Vec2) -> Vec2 {
        if self.changes_nothing() {
            return point;
        }
        let (sin, cos) = self.rotation.0.sin_cos();
        let offset = point - self.pivot_position;
        let turned_back = Vec2::new(
            offset.x * cos + offset.y * sin,
            offset.y * cos - offset.x * sin,
        );
        self.pivot + turned_back / self.scale
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct UiScissor {
    pub x: i32,
    pub y: i32,
    pub width: u32,
    pub height: u32,
}
impl UiScissor {
    fn whole(width: u32, height: u32) -> Self {
        Self {
            x: 0,
            y: 0,
            width,
            height,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiDrawCommand {
    pub first_index: u32,
    pub index_count: u32,
    pub vertex_offset: i32,
    pub scissor: UiScissor,
    pub texture: u32,
    pub shape: UiShape,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct UiQuad {
    pub min: Vec2,
    pub size: Vec2,
    pub uv_min: Vec2,
    pub uv_max: Vec2,
}

#[derive(Clone, Copy, Debug)]
pub struct UiTextDraw<'a> {
    pub quads: &'a [UiQuad],
    pub offset: Vec2,
    pub color: u32,
    /// How far the letters grow on every side; an outline is the grown letters drawn under the plain ones.
    pub grow_pixels: f32,
    pub texture: u32,
    pub transform: UiTransform,
    pub scissor: Option<UiScissor>,
    /// The share of `quads` drawn, from the first.
    pub visible_ratio: f32,
}
impl Default for UiTextDraw<'_> {
    fn default() -> Self {
        Self {
            quads: &[],
            offset: Vec2::ZERO,
            color: u32::MAX,
            grow_pixels: 0.0,
            texture: NO_TEXTURE,
            transform: UiTransform::default(),
            scissor: None,
            visible_ratio: 1.0,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct UiRectDraw {
    pub rect: UiRect,
    pub fill_color: u32,
    pub texture: u32,
    pub uv_min: Vec2,
    pub uv_max: Vec2,
    pub scissor: Option<UiScissor>,
}
impl Default for UiRectDraw {
    fn default() -> Self {
        Self {
            rect: UiRect::default(),
            fill_color: u32::MAX,
            texture: NO_TEXTURE,
            uv_min: Vec2::ZERO,
            uv_max: Vec2::splat(1.0),
            scissor: None,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub struct UiNineSliceDraw {
    pub min: Vec2,
    pub size: Vec2,
    /// Left, top, right, bottom.
    pub slice_image_pixels: Vec4,
    pub image_size_pixels: Vec2,
    pub scale: f32,
    pub color: u32,
    pub texture: u32,
    pub transform: UiTransform,
    pub scissor: Option<UiScissor>,
}
impl Default for UiNineSliceDraw {
    fn default() -> Self {
        Self {
            min: Vec2::ZERO,
            size: Vec2::ZERO,
            slice_image_pixels: Vec4::ZERO,
            image_size_pixels: Vec2::splat(1.0),
            scale: 1.0,
            color: u32::MAX,
            texture: NO_TEXTURE,
            transform: UiTransform::default(),
            scissor: None,
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct UiDrawList {
    pub display_width: u32,
    pub display_height: u32,
    pub vertices: Vec<UiVertex>,
    pub indices: Vec<u32>,
    pub commands: Vec<UiDrawCommand>,
}

impl UiDrawCommand {
    /// Whether nothing under this rect shows.
    fn hides_display(&self, list: &UiDrawList, is_opaque_texture: impl Fn(u32) -> bool) -> bool {
        let UiShape::Rect(rect) = &self.shape else {
            return false;
        };
        let is_opaque = |color: u32| color >> 24 == 0xFF;
        let is_whole = rect.corner_radii == Vec4::ZERO
            && rect.rotation.0 == 0.0
            && rect.radial_fraction >= 1.0;
        let display = UiScissor::whole(list.display_width, list.display_height);
        let end = rect.min + rect.size;
        let fills_display = rect.min.x.max(rect.min.y) <= 0.0
            && end.x >= display.width as f32
            && end.y >= display.height as f32;
        self.scissor == display
            && is_whole
            && fills_display
            && is_opaque(list.vertices[self.vertex_offset as usize].color)
            && (rect.gradient_direction == Vec2::ZERO || is_opaque(rect.gradient_end_color))
            && (rect.border_width <= 0.0 || is_opaque(rect.border_color))
            && is_opaque_texture(self.texture)
    }
}

impl UiDrawList {
    pub fn new(display_width: u32, display_height: u32) -> Self {
        Self {
            display_width,
            display_height,
            ..Self::default()
        }
    }
    pub fn is_empty(&self) -> bool {
        self.commands.is_empty()
    }
    /// Whether one rect or image, such as the page of a menu, leaves nothing of the scene under the UI to see.
    /// `is_opaque_texture` is also asked about `NO_TEXTURE`.
    pub fn hides_scene(&self, is_opaque_texture: impl Fn(u32) -> bool) -> bool {
        self.commands
            .iter()
            .any(|command| command.hides_display(self, &is_opaque_texture))
    }
    /// Empties it in the same memory.
    pub fn clear(&mut self) {
        self.vertices.clear();
        self.indices.clear();
        self.commands.clear();
    }

    pub fn append(&mut self, other: &Self) {
        let (first_index, first_vertex) = (self.indices.len() as u32, self.vertices.len() as i32);
        self.vertices.extend_from_slice(&other.vertices);
        self.indices.extend_from_slice(&other.indices);
        self.commands
            .extend(other.commands.iter().map(|command| UiDrawCommand {
                first_index: command.first_index + first_index,
                vertex_offset: command.vertex_offset + first_vertex,
                ..*command
            }));
    }

    /// Draws the vertices and indices that were added since the list had these lengths.
    fn draw(
        &mut self,
        (first_vertex, first_index): (usize, usize),
        draw: (UiShape, u32, Option<UiScissor>),
    ) {
        let (shape, texture, scissor) = draw;
        let whole = UiScissor::whole(self.display_width, self.display_height);
        self.commands.push(UiDrawCommand {
            first_index: first_index as u32,
            index_count: (self.indices.len() - first_index) as u32,
            vertex_offset: first_vertex as i32,
            scissor: scissor.unwrap_or(whole),
            texture,
            shape,
        });
    }
    fn lengths(&self) -> (usize, usize) {
        (self.vertices.len(), self.indices.len())
    }
    fn add_quad(&mut self, quad: &UiQuad, color: u32, base: u32, place: impl Fn(Vec2) -> Vec2) {
        let (min, max) = (quad.min, quad.min + quad.size);
        let corners = [
            (min, quad.uv_min),
            (
                Vec2::new(max.x, min.y),
                Vec2::new(quad.uv_max.x, quad.uv_min.y),
            ),
            (max, quad.uv_max),
            (
                Vec2::new(min.x, max.y),
                Vec2::new(quad.uv_min.x, quad.uv_max.y),
            ),
        ];
        self.vertices.extend(corners.map(|(point, uv)| UiVertex {
            position: place(point),
            uv,
            color,
        }));
        self.indices
            .extend([0, 1, 2, 0, 2, 3].map(|corner| base + corner));
    }

    fn add_rect_as(&mut self, draw: &UiRectDraw, shape: UiShape) {
        let start = self.lengths();
        let center = draw.rect.min + draw.rect.size * 0.5;
        let turn = UiTransform {
            pivot: center,
            pivot_position: center,
            rotation: draw.rect.rotation,
            ..UiTransform::default()
        };
        let quad = UiQuad {
            min: draw.rect.min,
            size: draw.rect.size,
            uv_min: draw.uv_min,
            uv_max: draw.uv_max,
        };
        self.add_quad(&quad, draw.fill_color, 0, turn.placer());
        self.draw(start, (shape, draw.texture, draw.scissor));
    }
    pub fn add_rect(&mut self, draw: &UiRectDraw) {
        self.add_rect_as(draw, UiShape::Rect(draw.rect));
    }
    /// The texture of `draw` holds the brightness.
    pub fn add_video(
        &mut self,
        draw: &UiRectDraw,
        chroma_blue_texture: u32,
        chroma_red_texture: u32,
    ) {
        self.add_rect_as(
            draw,
            UiShape::Video {
                rect: draw.rect,
                chroma_blue_texture,
                chroma_red_texture,
            },
        );
    }

    pub fn add_nine_slice(&mut self, draw: &UiNineSliceDraw) {
        let (size, image) = (draw.size, draw.image_size_pixels);
        if size.x <= 0.0 || size.y <= 0.0 || image.x <= 0.0 || image.y <= 0.0 {
            return;
        }
        let slice = draw.slice_image_pixels;
        // Where the four lines across one direction lie, and in the image.
        let lines = |min: f32, size: f32, near: f32, far: f32, image: f32| {
            let (mut first, mut last) = (near * draw.scale, far * draw.scale);
            if first + last > size {
                let fit = size / (first + last);
                (first, last) = (first * fit, last * fit);
            }
            let places = [min, min + first, min + size - last, min + size];
            let uvs = [
                0.0,
                (near / image).clamp(0.0, 1.0),
                (1.0 - far / image).clamp(0.0, 1.0),
                1.0,
            ];
            (places, uvs)
        };
        let (xs, us) = lines(draw.min.x, size.x, slice.x, slice.z, image.x);
        let (ys, vs) = lines(draw.min.y, size.y, slice.y, slice.w, image.y);
        let start = self.lengths();
        let place = draw.transform.placer();
        for (y, v) in ys.into_iter().zip(vs) {
            self.vertices
                .extend(xs.into_iter().zip(us).map(|(x, u)| UiVertex {
                    position: place(Vec2::new(x, y)),
                    uv: Vec2::new(u, v),
                    color: draw.color,
                }));
        }
        for top_left in [0, 1, 2, 4, 5, 6, 8, 9, 10] {
            self.indices
                .extend([0, 1, 5, 0, 5, 4].map(|corner| top_left + corner));
        }
        self.draw(start, (UiShape::Triangles, draw.texture, draw.scissor));
    }

    pub fn add_sdf_text(&mut self, draw: &UiTextDraw) {
        let visible =
            (draw.visible_ratio.clamp(0.0, 1.0) * draw.quads.len() as f32).ceil() as usize;
        if visible == 0 {
            return;
        }
        let start = self.lengths();
        let place = draw.transform.placer();
        for (quad, base) in draw.quads[..visible].iter().zip((0..).step_by(4)) {
            self.add_quad(
                &UiQuad {
                    min: quad.min + draw.offset,
                    ..*quad
                },
                draw.color,
                base,
                &place,
            );
        }
        self.draw(
            start,
            (
                UiShape::SdfText {
                    grow_pixels: draw.grow_pixels,
                },
                draw.texture,
                draw.scissor,
            ),
        );
    }
}
