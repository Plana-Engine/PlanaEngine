//! Turns the light of the picture into the colors of a display.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::{draw_fullscreen, fullscreen_light_pipeline};
use crate::gpu_types::{DisplayOutputPushConstants, FxaaPushConstants, ToneMapPushConstants};
use crate::grading_cube::GradingCube;
use crate::post_process::PictureInputs;
use crate::settings::{AntiAliasingMode, PostProcessSettings};
use crate::surface_pipelines::HDR_FORMAT;

pub const DISPLAY_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

pub struct ToneMapping {
    tone_map: RenderPipeline,
    display: RenderPipeline,
    fxaa: RenderPipeline,
}

pub struct ToneMappingTargets {
    mapped: TargetTexture,
    pub display: TargetTexture,
}

impl ToneMappingTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            mapped: gpu.target("tone mapped", size, HDR_FORMAT),
            display: gpu.target("display", size, DISPLAY_FORMAT),
        }
    }
}

/// The picture blurred by a filter before the lens.
pub struct Diffusion<'a> {
    pub light: &'a wgpu::TextureView,
    /// What makes an even picture as bright as it was before the filter.
    pub even_scale: f32,
}

/// The light of the picture and what the passes before made of it.
pub struct ToneMappingInputs<'a> {
    pub color: &'a wgpu::TextureView,
    pub velocity: &'a wgpu::TextureView,
    pub exposure: &'a wgpu::Buffer,
    pub local_exposure: Option<&'a wgpu::Buffer>,
    pub bloom: Option<&'a wgpu::TextureView>,
    pub diffusion: Option<Diffusion<'a>>,
    pub tone_curve: &'a wgpu::Buffer,
}

fn constants_of(settings: &PostProcessSettings, temporal_frame: u32) -> ToneMapPushConstants {
    let effects = &settings.screen_effects;
    let mut constants = ToneMapPushConstants {
        has_exposure: u32::from(!settings.visualization_mode.shows_values()),
        tone_map_operator: settings.tone_mapper as u32,
        vignette_strength: effects.vignette_strength.clamp(0.0, 1.0),
        vignette_start_fraction: effects.vignette_start_fraction.clamp(0.0, 0.99),
        film_grain_strength: effects.film_grain_strength.clamp(0.0, 1.0),
        frame_index: temporal_frame,
        bloom_intensity: settings.bloom.intensity_scale,
        diffusion_strength: settings.bloom.diffusion_strength.clamp(0.0, 1.0),
        lut_strength: settings.color_grading.lut_strength,
        ..Default::default()
    };
    let grading = &settings.color_grading;
    if grading.enabled {
        let with = |tint: plana_core::math::Vec3, w| tint.extend(w).to_array();
        constants.color_grading_enabled = 1;
        constants.shadow_tint_and_pivot = with(grading.shadow_tint, grading.shadow_mid_pivot);
        constants.midtone_tint_and_pivot = with(grading.midtone_tint, grading.mid_highlight_pivot);
        constants.highlight_tint_and_saturation = with(grading.highlight_tint, grading.saturation);
        constants.contrast = grading.contrast;
    }
    constants
}

impl ToneMapping {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let to_display = |module| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(DISPLAY_FORMAT.into())],
                ..RenderRecipe::fullscreen(module, "FragmentMain")
            })
        };
        Ok(Self {
            tone_map: fullscreen_light_pipeline(gpu, "ToneMap", "FragmentMain")?,
            display: to_display("DisplayOutput")?,
            fxaa: to_display("Fxaa")?,
        })
    }

    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &PostProcessSettings,
        picture: &PictureInputs<'_>,
        inputs: &ToneMappingInputs<'_>,
        grading_cube: &mut GradingCube,
        targets: &ToneMappingTargets,
    ) -> Result<()> {
        let dither_step = if settings.visualization_mode.shows_values() {
            0.0
        } else {
            1.0 / 255.0
        };
        let grading = &settings.color_grading;
        let wanted_lut = grading.lut.as_ref().filter(|_| grading.enabled);
        let lut = grading_cube.view_of(gpu, wanted_lut).cloned();
        let mut constants = constants_of(settings, picture.view.temporal_frame);
        constants.has_local_exposure_grid = u32::from(inputs.local_exposure.is_some());
        constants.has_bloom = u32::from(inputs.bloom.is_some());
        if let Some(diffusion) = &inputs.diffusion {
            constants.has_diffusion = 1;
            constants.diffusion_glow_scale = diffusion.even_scale;
        }
        if let (Some(_), Some(wanted)) = (&lut, wanted_lut) {
            constants.has_lut = 1;
            constants.lut_size = wanted.size as f32;
        }
        let texture = |view: Option<_>| view.map_or(BindResource::Nothing, BindResource::Texture);
        let diffusion = inputs.diffusion.as_ref().map(|diffusion| diffusion.light);
        let local_exposure = inputs.local_exposure;
        let reads = [
            ("Hdr", inputs.color.into()),
            ("Exposure", inputs.exposure.into()),
            ("ToneCurve", inputs.tone_curve.into()),
            (
                "LocalExposureGrid",
                local_exposure.map_or(BindResource::Nothing, BindResource::Buffer),
            ),
            ("Bloom", texture(inputs.bloom)),
            ("Diffusion", texture(diffusion)),
            ("Lut", texture(lut.as_ref())),
        ];
        let group = self.tone_map.bind(gpu, 3, &reads)?;
        draw_fullscreen(
            encoder,
            &targets.mapped.view,
            &self.tone_map,
            &group,
            &constants,
        );

        let inverse_resolution = picture.inverse_resolution();
        let source = ("Source", (&targets.mapped.read_view).into());
        let output = &targets.display.view;
        if settings.anti_aliasing == AntiAliasingMode::Fxaa {
            let group = self.fxaa.bind(gpu, 3, &[source])?;
            let constants = FxaaPushConstants {
                dither_step,
                inverse_resolution,
                padding0: [0; 1],
            };
            draw_fullscreen(encoder, output, &self.fxaa, &group, &constants);
            return Ok(());
        }
        let reads = [source, ("Velocity", inputs.velocity.into())];
        let group = self.display.bind(gpu, 3, &reads)?;
        let constants = DisplayOutputPushConstants {
            inverse_resolution,
            sharpness: if settings.anti_aliasing == AntiAliasingMode::Taa {
                settings
                    .advanced
                    .taa_motion_sharpen_strength
                    .clamp(0.0, 1.0)
            } else {
                0.0
            },
            dither_step,
        };
        draw_fullscreen(encoder, output, &self.display, &group, &constants);
        Ok(())
    }
}
