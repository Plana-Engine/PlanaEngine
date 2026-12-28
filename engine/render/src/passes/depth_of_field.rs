//! Blurs what lies outside the depth that the lens is focused on.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, TargetTexture};

use super::{draw_fullscreen, fullscreen_light_pipeline};
use crate::camera::Projection;
use crate::gpu_types::DofPushConstants;
use crate::post_process::PictureInputs;
use crate::settings::{DepthOfFieldSettings, REFERENCE_HEIGHT_PIXELS};
use crate::surface_pipelines::HDR_FORMAT;

pub struct DepthOfField {
    blur: RenderPipeline,
}

impl DepthOfField {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            blur: fullscreen_light_pipeline(gpu, "DepthOfField", "FragmentMain")?,
        })
    }

    /// Gives back the picture to go on with, which is `color` when nothing is blurred.
    pub fn record<'a>(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &DepthOfFieldSettings,
        inputs: &PictureInputs<'_>,
        color: &'a wgpu::TextureView,
        target: &'a mut Option<TargetTexture>,
    ) -> Result<&'a wgpu::TextureView> {
        // The rays of an orthographic view meet in no lens.
        let Projection::Perspective { fov_y_radians } = inputs.view.camera.projection else {
            return Ok(color);
        };
        if !settings.enabled {
            return Ok(color);
        }
        let height_pixels = inputs.view.size.1 as f32;
        let sensor_height_m = settings.sensor_height_mm.max(1.0) * 0.001;
        let focal_length_m = sensor_height_m * 0.5 / (fov_y_radians * 0.5).tan().max(1e-3);
        let focus_distance_m = settings.focus_distance_m.max(focal_length_m + 0.01);
        let aperture_diameter_m = focal_length_m / settings.aperture_f_stop.max(0.1);
        let magnification = focal_length_m / (focus_distance_m - focal_length_m);
        let max_radius_pixels = (settings.max_coc_radius_pixels * height_pixels
            / REFERENCE_HEIGHT_PIXELS)
            .clamp(1.0, 32.0);
        let constants = DofPushConstants {
            inverse_resolution: inputs.inverse_resolution(),
            near_plane: inputs.view.camera.near_plane_m,
            far_plane: inputs.view.camera.far_plane_m,
            focus_distance: focus_distance_m,
            coc_pixel_scale: aperture_diameter_m * magnification / sensor_height_m * height_pixels,
            max_coc_radius_pixels: max_radius_pixels,
            radius_step_scale: (max_radius_pixels / 12.0).max(1.0),
        };
        let reads = [("Hdr", color.into()), ("Depth", inputs.depth.into())];
        let group = self.blur.bind(gpu, 3, &reads)?;
        let size = inputs.view.size;
        let target = target.get_or_insert_with(|| gpu.target("depth of field", size, HDR_FORMAT));
        draw_fullscreen(encoder, &target.view, &self.blur, &group, &constants);
        Ok(&target.read_view)
    }
}
