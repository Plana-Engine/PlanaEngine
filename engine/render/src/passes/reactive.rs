//! Where particles, rain and snow cover the picture. Temporal anti-aliasing trusts the last frames less there, as they
//! have no velocity of their own.

use plana_rhi::wgpu;
use plana_rhi::{Gpu, TargetTexture};

use super::color_attachment;

pub const REACTIVE_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R8Unorm;

pub struct ReactiveImage {
    image: TargetTexture,
    is_drawn: bool,
}

impl ReactiveImage {
    pub fn new(gpu: &Gpu, size: (u32, u32)) -> Self {
        Self {
            image: gpu.target("reactive", size, REACTIVE_FORMAT),
            is_drawn: false,
        }
    }

    pub fn begin_frame(&mut self) {
        self.is_drawn = false;
    }

    /// For a pass that draws into it. The first one of a frame clears it.
    pub fn attachment(&mut self) -> wgpu::RenderPassColorAttachment<'_> {
        let clear = (!self.is_drawn).then_some(wgpu::Color::BLACK);
        self.is_drawn = true;
        color_attachment(&self.image.view, clear)
    }

    /// `None` when nothing was drawn into it in this frame.
    pub fn view(&self) -> Option<&wgpu::TextureView> {
        self.is_drawn.then_some(&self.image.read_view)
    }
}
