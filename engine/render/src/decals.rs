//! The decals of a frame, as the shaders read them.

use plana_core::math::{self, Vec3, WorldPosition};

use crate::assets::SlotFinder;
use crate::camera::Camera;
use crate::gpu_types::{GpuDecal, GpuSceneGlobals};
use crate::light_clusters::{ClusterView, Clusters, TurnedBox};
use crate::scene::{Decal, RenderScene};

/// Indices of the decals in the order they are laid over each other. When there are too many, the nearest are kept.
pub fn decal_draw_order(decals: &[Decal], eye: WorldPosition, max_decals: usize) -> Vec<usize> {
    let mut order: Vec<_> = (0..decals.len()).collect();
    if order.len() > max_decals {
        let distance = |&index: &usize| decals[index].position.distance_squared_to(eye);
        order.sort_by(|a, b| distance(a).total_cmp(&distance(b)));
        order.truncate(max_decals);
        order.sort_unstable();
    }
    order.sort_by_key(|&index| decals[index].sort_order);
    order
}

#[derive(Default)]
pub struct Decals {
    pub decals: Vec<GpuDecal>,
    /// In the space of the view.
    boxes: Vec<TurnedBox>,
}

impl Decals {
    pub fn of_scene(scene: &RenderScene, camera: &Camera, slots: &mut SlotFinder<'_>) -> Self {
        let view = camera.camera_relative_view();
        let mut placed = Self::default();
        let max_decals = scene.decal_settings.max_decals as usize;
        for index in decal_draw_order(&scene.decals, camera.world_origin, max_decals) {
            let decal = &scene.decals[index];
            let center = decal.position.offset_from(camera.world_origin).as_vec3();
            let half = decal.half_extents_m;
            let banks = match &decal.banks {
                Some(banks) => slots.river_banks(banks),
                None => Some(0.0),
            };
            // Without its texture a decal would fill its whole box.
            let color = slots.texture(decal.base_color_texture.as_ref());
            let (Some(banks), Some(color)) = (banks, color) else {
                continue;
            };
            // Turns a place into its share of the way to the side of the box.
            let over_half =
                |axis: Vec3, half: f32, w| (axis / math::max(half, 1.0e-4)).extend(w).to_array();
            placed.decals.push(GpuDecal {
                right_and_texture: over_half(decal.right, half.x, color),
                up_and_banks: over_half(decal.up, half.y, banks),
                forward: over_half(decal.forward, half.z, 0.0),
                center_and_wetness: center.extend(decal.wetness_ratio).to_array(),
                color_and_opacity: decal.color.extend(decal.opacity).to_array(),
                params: [
                    decal.roughness,
                    decal.roughness_blend,
                    decal.cos_fade_start,
                    decal.cos_fade_end,
                ],
            });
            placed.boxes.push(TurnedBox {
                center: view.transform_point3(center),
                half_axes: [
                    decal.right * half.x,
                    decal.up * half.y,
                    decal.forward * half.z,
                ]
                .map(|axis| view.transform_vector3(axis)),
            });
        }
        placed
    }

    pub fn fill_clusters(&self, camera: &Camera, clusters: &mut Clusters) {
        clusters.build(&ClusterView::of_camera(camera), &self.boxes);
    }

    pub fn fill_globals(&self, globals: &mut GpuSceneGlobals) {
        globals.decal_count = self.decals.len() as u32;
    }
}
