//! Turns the light of the picture into the colors of a display.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RenderPipeline, RenderRecipe, StorageBuffer, TargetTexture};

use super::draw_fullscreen;
use super::surfaces::HDR_FORMAT;
use crate::gpu_types::{DisplayOutputPushConstants, FxaaPushConstants, ToneMapPushConstants};
use crate::post_process::PictureInputs;
use crate::settings::{AntiAliasingMode, PostProcessSettings, ToneCurveSettings};

pub const DISPLAY_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba8Unorm;

pub struct ToneMapping {
    tone_map: RenderPipeline,
    display: RenderPipeline,
    fxaa: RenderPipeline,
    tone_curve: StorageBuffer<ToneCurveSettings>,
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

fn constants_of(settings: &PostProcessSettings, temporal_frame: u32) -> ToneMapPushConstants {
    let effects = &settings.screen_effects;
    let mut constants = ToneMapPushConstants {
        has_exposure: 1,
        tone_map_operator: settings.tone_mapper as u32,
        vignette_strength: effects.vignette_strength.clamp(0.0, 1.0),
        vignette_start_fraction: effects.vignette_start_fraction.clamp(0.0, 0.99),
        film_grain_strength: effects.film_grain_strength.clamp(0.0, 1.0),
        frame_index: temporal_frame,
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
        let pipeline = |module, format: wgpu::TextureFormat| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(format.into())],
                ..RenderRecipe::fullscreen(module, "FragmentMain")
            })
        };
        Ok(Self {
            tone_map: pipeline("ToneMap", HDR_FORMAT)?,
            display: pipeline("DisplayOutput", DISPLAY_FORMAT)?,
            fxaa: pipeline("Fxaa", DISPLAY_FORMAT)?,
            tone_curve: StorageBuffer::new(gpu, "tone curve"),
        })
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &PostProcessSettings,
        inputs: &PictureInputs<'_>,
        color: &wgpu::TextureView,
        exposure: &wgpu::Buffer,
        targets: &ToneMappingTargets,
    ) -> Result<()> {
        const DITHER_STEP: f32 = 1.0 / 255.0;
        self.tone_curve.write(gpu, &[settings.tone_curve]);
        let reads = [
            ("Hdr", color.into()),
            ("Exposure", exposure.into()),
            ("ToneCurve", (&self.tone_curve.buffer).into()),
            ("LocalExposureGrid", BindResource::Nothing),
            ("Bloom", BindResource::Nothing),
            ("Diffusion", BindResource::Nothing),
            ("Lut", BindResource::Nothing),
            ("TonyLut", BindResource::Nothing),
        ];
        let group = self.tone_map.bind(gpu, 3, &reads)?;
        let constants = constants_of(settings, inputs.view.temporal_frame);
        draw_fullscreen(
            encoder,
            &targets.mapped.view,
            &self.tone_map,
            &group,
            &constants,
        );

        let inverse_resolution = inputs.inverse_resolution();
        let source = ("Source", (&targets.mapped.read_view).into());
        let output = &targets.display.view;
        if settings.anti_aliasing == AntiAliasingMode::Fxaa {
            let group = self.fxaa.bind(gpu, 3, &[source])?;
            let constants = FxaaPushConstants {
                inverse_resolution,
                dither_step: DITHER_STEP,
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
            dither_step: DITHER_STEP,
        };
        draw_fullscreen(encoder, output, &self.display, &group, &constants);
        Ok(())
    }
}
