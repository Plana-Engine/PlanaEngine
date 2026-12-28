//! Smears what moves while the shutter is open.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, TargetTexture};

use super::{draw_fullscreen, fullscreen_light_pipeline};
use crate::camera::Projection;
use crate::gpu_types::MotionBlurPushConstants;
use crate::post_process::PictureInputs;
use crate::settings::{PostProcessSettings, REFERENCE_HEIGHT_PIXELS};
use crate::surface_pipelines::HDR_FORMAT;

pub struct MotionBlur {
    blur: RenderPipeline,
}

impl MotionBlur {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            blur: fullscreen_light_pipeline(gpu, "MotionBlur", "FragmentMain")?,
        })
    }

    /// Gives back the picture to go on with, which is `color` when nothing is blurred.
    pub fn record<'a>(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &PostProcessSettings,
        inputs: &PictureInputs<'_>,
        color: &'a wgpu::TextureView,
        target: &'a mut Option<TargetTexture>,
    ) -> Result<&'a wgpu::TextureView> {
        let blur = &settings.motion_blur;
        if !blur.enabled || blur.shutter_fraction <= 0.0 {
            return Ok(color);
        }
        let camera = &inputs.view.camera;
        let (width, height) = inputs.view.size;
        let (width, height) = (width as f32, height as f32);
        let is_orthographic = matches!(camera.projection, Projection::Orthographic { .. });
        let constants = MotionBlurPushConstants {
            sample_count: blur.sample_count.clamp(2, 32),
            resolution: [width, height],
            inverse_resolution: inputs.inverse_resolution(),
            near_plane: camera.near_plane_m,
            far_plane: camera.far_plane_m,
            shutter_fraction: blur.shutter_fraction,
            max_radius_pixels: (blur.max_radius_pixels * height / REFERENCE_HEIGHT_PIXELS)
                .clamp(1.0, 64.0),
            frame_index: inputs.view.temporal_frame,
            soft_depth_extent_m: settings.advanced.motion_blur_depth_extent_m.max(0.001),
            orthographic: u32::from(is_orthographic),
        };
        let reads = [
            ("Hdr", color.into()),
            ("Velocity", inputs.velocity.into()),
            ("Depth", inputs.depth.into()),
        ];
        let group = self.blur.bind(gpu, 3, &reads)?;
        let size = inputs.view.size;
        let target = target.get_or_insert_with(|| gpu.target("motion blur", size, HDR_FORMAT));
        draw_fullscreen(encoder, &target.view, &self.blur, &group, &constants);
        Ok(&target.read_view)
    }
}
