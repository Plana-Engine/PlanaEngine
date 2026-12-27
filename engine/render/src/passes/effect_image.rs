//! Images that what floats in the air is drawn into, beside the picture.

use plana_rhi::wgpu;
use plana_rhi::{Gpu, TargetTexture};

use super::color_attachment;

/// Where particles, rain and snow cover the picture. Temporal anti-aliasing trusts the last frames less there, as they
/// have no velocity of their own.
pub const REACTIVE_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R8Unorm;
/// How far particles bend the view behind them.
pub const REFRACTION_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg16Float;

/// Many passes draw into it, and often none of them is in a frame.
pub struct EffectImage {
    image: TargetTexture,
    is_drawn: bool,
}

impl EffectImage {
    pub fn new(
        gpu: &Gpu,
        label: &'static str,
        size: (u32, u32),
        format: wgpu::TextureFormat,
    ) -> Self {
        Self {
            image: gpu.target(label, size, format),
            is_drawn: false,
        }
    }

    pub fn begin_frame(&mut self) {
        self.is_drawn = false;
    }

    /// For a pass that draws into it. The first one of a frame clears it.
    pub fn attachment(&mut self) -> wgpu::RenderPassColorAttachment<'_> {
        let clear = (!self.is_drawn).then_some(wgpu::Color::TRANSPARENT);
        self.is_drawn = true;
        color_attachment(&self.image.view, clear)
    }

    /// `None` when nothing was drawn into it in this frame.
    pub fn view(&self) -> Option<&wgpu::TextureView> {
        self.is_drawn.then_some(&self.image.read_view)
    }
}
