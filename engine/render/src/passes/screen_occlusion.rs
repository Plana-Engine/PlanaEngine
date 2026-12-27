//! How much of the sky and of the sun the things close to a surface hide: ambient occlusion and contact shadows, both
//! worked out from the depth of the picture.

use plana_core::error::Result;
use plana_core::math::Vec3;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::draw_fullscreen;
use crate::globals::FrameView;
use crate::gpu_types::{
    SCREEN_OCCLUSION_FLAG_AO, SCREEN_OCCLUSION_FLAG_CONTACT, ScreenOcclusionPushConstants,
};
use crate::scene::RenderScene;
use crate::settings::AntiAliasingMode;

/// The share of the sky, then of the sun.
const FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg16Float;

pub struct ScreenOcclusion {
    trace: RenderPipeline,
    denoise: RenderPipeline,
}

pub struct ScreenOcclusionTargets {
    /// Every other column.
    traced: TargetTexture,
    pub finished: TargetTexture,
}

impl ScreenOcclusionTargets {
    pub fn new(gpu: &Gpu, (width, height): (u32, u32)) -> Self {
        let half = (width.div_ceil(2), height);
        Self {
            traced: gpu.target("traced occlusion", half, FORMAT),
            finished: gpu.target("occlusion", (width, height), FORMAT),
        }
    }
}

fn constants_of(scene: &RenderScene, view: &FrameView) -> ScreenOcclusionPushConstants {
    let occlusion = &scene.post_process.ambient_occlusion;
    let advanced = &scene.post_process.advanced;
    let camera = &view.camera;
    let shape = camera.view_shape();
    let to_sun = camera
        .camera_relative_view()
        .transform_direction(view.to_sun);
    // The shader looks along +Z.
    let to_sun = Vec3::new(to_sun.x, to_sun.y, -to_sun.z).normalize();
    let contact_length_m = scene.environment.contact_shadow_length_m;
    let flag = |set, flag| if set { flag } else { 0 };
    ScreenOcclusionPushConstants {
        flags: flag(occlusion.enabled, SCREEN_OCCLUSION_FLAG_AO)
            | flag(contact_length_m > 0.0, SCREEN_OCCLUSION_FLAG_CONTACT),
        noise_frame: if scene.post_process.anti_aliasing == AntiAliasingMode::Taa {
            view.temporal_frame % 64
        } else {
            0
        },
        inverse_resolution: view.inverse_size(),
        jitter_ndc: view.jitter_ndc.to_array(),
        near_plane: camera.near_plane_m,
        far_plane: camera.far_plane_m,
        half_slope_x: shape.half_slope.x,
        half_slope_y: shape.half_slope.y,
        half_offset_x: shape.half_offset.x,
        half_offset_y: shape.half_offset.y,
        orthographic: u32::from(camera.is_orthographic()),
        ao_radius_m: occlusion.radius_m,
        ao_falloff_range: occlusion.falloff_range_fraction,
        ao_power: occlusion.power_exponent,
        ao_slice_count: occlusion.slice_count.clamp(1, 4),
        ao_steps_per_slice: occlusion.steps_per_slice.clamp(1, 8),
        contact_length_m,
        sun_direction_view: to_sun.extend(0.0).to_array(),
        contact_thickness_m: advanced.contact_shadow_thickness_m,
        contact_thickness_per_m: advanced.contact_shadow_thickness_per_m,
        contact_step_count: advanced.contact_shadow_steps.clamp(1, 128),
    }
}

impl ScreenOcclusion {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |entry| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(FORMAT.into())],
                ..RenderRecipe::fullscreen("ScreenOcclusion", entry)
            })
        };
        Ok(Self {
            trace: pipeline("OcclusionMain")?,
            denoise: pipeline("DenoiseMain")?,
        })
    }

    pub fn is_wanted(scene: &RenderScene) -> bool {
        let contact_shadows = scene.environment.contact_shadow_length_m > 0.0;
        !scene.objects.is_empty()
            && (scene.post_process.ambient_occlusion.enabled || contact_shadows)
    }

    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        scene: &RenderScene,
        view: &FrameView,
        depth: &wgpu::TextureView,
        targets: &ScreenOcclusionTargets,
    ) -> Result<()> {
        let constants = constants_of(scene, view);
        let depth = ("Depth", depth.into());
        let group = self.trace.bind(gpu, 3, &[depth])?;
        let traced = &targets.traced;
        draw_fullscreen(encoder, &traced.view, &self.trace, &group, &constants);

        let source = ("Source", (&traced.read_view).into());
        let group = self.denoise.bind(gpu, 3, &[depth, source])?;
        let finished = &targets.finished.view;
        draw_fullscreen(encoder, finished, &self.denoise, &group, &constants);
        Ok(())
    }
}
