use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_core::ui_draw::{NO_TEXTURE, UiDrawCommand, UiDrawList, UiScissor, UiShape};
use plana_render::camera::Camera;

use crate::shape_painter::{ShapePainter, paint_shapes};

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct WorldRay {
    pub origin: WorldPosition,
    pub direction: Vec3,
}

/// The 3D view as drawn on the Editor's screen: its camera and its place in display pixels.
#[derive(Clone, Copy, Debug)]
pub struct ViewportView {
    pub camera: Camera,
    pub min_pixels: Vec2,
    pub size_pixels: Vec2,
}

impl ViewportView {
    /// `None` for a point behind the camera.
    pub fn to_pixels(&self, point: WorldPosition) -> Option<Vec2> {
        let offset = point.offset_from(self.camera.world_origin).as_vec3();
        let clip = self.camera.camera_relative_view_projection() * offset.extend(1.0);
        if clip.w > 0.0 && clip.z >= 0.0 {
            let from_corner = Vec2::new(clip.x / clip.w + 1.0, 1.0 - clip.y / clip.w) * 0.5;
            Some(self.min_pixels + from_corner * self.size_pixels)
        } else {
            None
        }
    }

    pub fn ray_through(&self, pixels: Vec2) -> WorldRay {
        let share = (pixels - self.min_pixels) / self.size_pixels;
        let ray = self
            .camera
            .view_ray(Vec2::new(share.x * 2.0 - 1.0, 1.0 - share.y * 2.0));
        WorldRay {
            origin: self.camera.world_origin.translated(ray.origin_offset),
            direction: ray.direction,
        }
    }

    /// How long a line that faces the camera is at the point to cover one pixel.
    pub fn meters_per_pixel_at(&self, point: WorldPosition) -> f32 {
        let offset = point.offset_from(self.camera.world_origin).as_vec3();
        let depth = offset.dot(self.camera.forward.normalize());
        let depth = depth.max(self.camera.near_plane_m);
        2.0 * self.camera.view_shape().half_extent_at(depth).y / self.size_pixels.y
    }

    /// From the camera.
    pub fn direction_to(&self, point: WorldPosition) -> Vec3 {
        if self.camera.is_orthographic() {
            self.camera.forward.normalize()
        } else {
            let offset = point.offset_from(self.camera.world_origin);
            offset.as_vec3().normalize()
        }
    }

    /// Draws shapes over the view, cut at its edges.
    pub(crate) fn paint(&self, list: &mut UiDrawList, paint: impl FnOnce(&mut ShapePainter)) {
        let shapes = paint_shapes(self.size_pixels, paint);
        if shapes.indices.is_empty() {
            return;
        }
        list.commands.push(UiDrawCommand {
            first_index: list.indices.len() as u32,
            index_count: shapes.indices.len() as u32,
            vertex_offset: list.vertices.len() as i32,
            scissor: UiScissor {
                x: self.min_pixels.x as i32,
                y: self.min_pixels.y as i32,
                width: self.size_pixels.x as u32,
                height: self.size_pixels.y as u32,
            },
            texture: NO_TEXTURE,
            shape: UiShape::Triangles,
        });
        list.vertices.extend(shapes.vertices);
        list.indices.extend(shapes.indices);
    }
}
