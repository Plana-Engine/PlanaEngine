//! Everything that happens to the picture of the scene before it is shown.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, TargetTexture};

use crate::globals::FrameView;
use crate::passes::taa::{Taa, TaaHistory};
use crate::passes::tone_mapping::{ToneMapping, ToneMappingTargets};
use crate::settings::{AntiAliasingMode, PostProcessSettings};

/// What the passes read beside the picture itself.
pub struct PictureInputs<'a> {
    pub view: &'a FrameView,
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
    tone_mapping: ToneMapping,
}

pub struct PostProcessTargets {
    taa: TaaHistory,
    tone_mapping: ToneMappingTargets,
}

impl PostProcessTargets {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            taa: TaaHistory::new(gpu, size),
            tone_mapping: ToneMappingTargets::new(gpu, size),
        }
    }

    /// The next frame takes nothing from the ones before it.
    pub fn forget_last_frame(&mut self) {
        self.taa.forget();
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

impl PostProcess {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            taa: Taa::new(gpu)?,
            tone_mapping: ToneMapping::new(gpu)?,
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
        targets: &mut PostProcessTargets,
    ) -> Result<()> {
        let mut color = color;
        if settings.anti_aliasing == AntiAliasingMode::Taa {
            let history = &mut targets.taa;
            color = self
                .taa
                .record(gpu, encoder, settings, inputs, color, history)?;
        } else {
            targets.taa.forget();
        }
        self.tone_mapping.record(
            gpu,
            encoder,
            settings,
            inputs,
            color,
            exposure,
            &targets.tone_mapping,
        )
    }
}
