//! Everything that happens to the picture of the scene before it is shown.

use std::borrow::Cow;

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, StorageBuffer, TargetTexture};

use crate::color_luts::ColorLuts;
use crate::globals::FrameView;
use crate::passes::bloom::{Bloom, BloomChain, Glow};
use crate::passes::depth_of_field::DepthOfField;
use crate::passes::exposure::{Exposure, LocalExposure};
use crate::passes::motion_blur::MotionBlur;
use crate::passes::taa::{Taa, TaaHistory};
use crate::passes::tone_mapping::{Diffusion, ToneMapping, ToneMappingInputs, ToneMappingTargets};
use crate::settings::{AntiAliasingMode, PostProcessSettings, ToneCurveSettings, ToneMapOperator};
use crate::surface_pipelines::HDR_FORMAT;

/// What the passes read beside the picture itself.
pub struct PictureInputs<'a> {
    pub view: &'a FrameView,
    pub delta_sec: f32,
    pub depth: &'a wgpu::TextureView,
    pub velocity: &'a wgpu::TextureView,
    /// Where particles cover the picture, which have no velocity of their own.
    pub reactive: Option<&'a wgpu::TextureView>,
}

impl PictureInputs<'_> {
    pub fn inverse_resolution(&self) -> [f32; 2] {
        let (width, height) = self.view.size;
        [1.0 / width as f32, 1.0 / height as f32]
    }
}

pub struct PostProcess {
    taa: Taa,
    depth_of_field: DepthOfField,
    motion_blur: MotionBlur,
    exposure: Exposure,
    local_exposure: LocalExposure,
    bloom: Bloom,
    tone_mapping: ToneMapping,
    luts: ColorLuts,
    tone_curve: StorageBuffer<ToneCurveSettings>,
}

pub struct PostProcessTargets {
    size: (u32, u32),
    taa: TaaHistory,
    depth_of_field: TargetTexture,
    motion_blur: TargetTexture,
    bloom: BloomChain,
    /// Few looks use it.
    diffusion: Option<BloomChain>,
    tone_mapping: ToneMappingTargets,
}

impl PostProcessTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            size,
            taa: TaaHistory::new(gpu, size),
            depth_of_field: gpu.target("depth of field", size, HDR_FORMAT),
            motion_blur: gpu.target("motion blur", size, HDR_FORMAT),
            bloom: BloomChain::new(gpu, size),
            diffusion: None,
            tone_mapping: ToneMappingTargets::new(gpu, size),
        }
    }

    /// The light of the last frame's picture without noise. `None` when there is none that the next frame could follow,
    /// or without temporal anti-aliasing.
    #[expect(dead_code, reason = "the screen reflections will read it")]
    pub fn last_picture(&self) -> Option<&wgpu::TextureView> {
        self.taa.newest()
    }

    pub fn display(&self) -> &TargetTexture {
        &self.tone_mapping.display
    }
}

/// A picture that shows values as colors goes to the display without anything that would change them.
fn settings_that_apply(settings: &PostProcessSettings) -> Cow<'_, PostProcessSettings> {
    if !settings.visualization_mode.shows_values() {
        return Cow::Borrowed(settings);
    }
    let mut settings = settings.clone();
    settings.depth_of_field.enabled = false;
    settings.motion_blur.enabled = false;
    settings.bloom.enabled = false;
    settings.color_grading.enabled = false;
    settings.tone_mapper = ToneMapOperator::Neutral;
    settings.screen_effects.vignette_strength = 0.0;
    settings.screen_effects.film_grain_strength = 0.0;
    settings.advanced.local_exposure_highlight_contrast_scale = 1.0;
    settings.advanced.local_exposure_shadow_contrast_scale = 1.0;
    settings.advanced.taa_motion_sharpen_strength = 0.0;
    Cow::Owned(settings)
}

impl PostProcess {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            taa: Taa::new(gpu)?,
            depth_of_field: DepthOfField::new(gpu)?,
            motion_blur: MotionBlur::new(gpu)?,
            exposure: Exposure::new(gpu)?,
            local_exposure: LocalExposure::new(gpu)?,
            bloom: Bloom::new(gpu)?,
            tone_mapping: ToneMapping::new(gpu)?,
            luts: ColorLuts::new(gpu),
            tone_curve: StorageBuffer::new(gpu, "tone curve"),
        })
    }

    /// Of the last picture, for what glows as bright as the display can.
    pub fn exposure(&self) -> &wgpu::Buffer {
        self.exposure.state()
    }

    /// The next frame takes nothing from the ones before it.
    pub fn forget_last_frame(&mut self, targets: &mut PostProcessTargets) {
        self.exposure.forget();
        targets.taa.forget();
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        settings: &PostProcessSettings,
        inputs: &PictureInputs<'_>,
        color: &wgpu::TextureView,
        targets: &mut PostProcessTargets,
    ) -> Result<()> {
        let settings = &*settings_that_apply(settings);
        self.tone_curve.write(gpu, &[settings.tone_curve]);
        let tone_curve = &self.tone_curve.buffer;

        let mut color = color;
        if settings.anti_aliasing == AntiAliasingMode::Taa {
            let history = &mut targets.taa;
            color = self
                .taa
                .record(gpu, encoder, settings, inputs, color, history)?;
        } else {
            targets.taa.forget();
        }
        color = self.depth_of_field.record(
            gpu,
            encoder,
            &settings.depth_of_field,
            inputs,
            color,
            &targets.depth_of_field,
        )?;
        color =
            self.motion_blur
                .record(gpu, encoder, settings, inputs, color, &targets.motion_blur)?;
        self.exposure.record(
            gpu, encoder, settings, inputs, color, tone_curve, &self.luts,
        )?;
        let exposure = self.exposure.state();
        let local_exposure = self
            .local_exposure
            .record(gpu, encoder, settings, color, exposure)?;

        let blooms = &settings.bloom;
        let mut blur = |glow, chain| {
            let levels = BloomChain::used_levels(chain, blooms);
            self.bloom
                .record(gpu, encoder, glow, color, exposure, chain, levels)
        };
        let bloom = if blooms.enabled && blooms.intensity_scale > 0.0 {
            Some(blur(Glow::around_bright_places(blooms), &targets.bloom)?)
        } else {
            None
        };
        let diffusion = if blooms.enabled && blooms.diffusion_strength > 0.0 {
            let size = targets.size;
            let chain = targets
                .diffusion
                .get_or_insert_with(|| BloomChain::new(gpu, size));
            let glow = Glow::of_a_diffusion_filter(blooms);
            Some(Diffusion {
                light: blur(glow, chain)?,
                even_scale: glow.even_scale(chain.used_levels(blooms)),
            })
        } else {
            None
        };
        let look = ToneMappingInputs {
            color,
            velocity: inputs.velocity,
            exposure,
            local_exposure,
            bloom,
            diffusion,
            tone_curve,
        };
        self.tone_mapping.record(
            gpu,
            encoder,
            settings,
            inputs,
            &look,
            &mut self.luts,
            &targets.tone_mapping,
        )
    }
}
