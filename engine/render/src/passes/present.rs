//! Copies the finished picture into the window.

use plana_core::error::Result;
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe};

use super::color_attachment;

/// Made when the first window shows a picture, as it has the window's format.
#[derive(Default)]
pub struct Present {
    pipeline: Option<(wgpu::TextureFormat, RenderPipeline)>,
}

fn pipeline_for(gpu: &Gpu, format: wgpu::TextureFormat) -> Result<RenderPipeline> {
    gpu.render_pipeline(&RenderRecipe {
        targets: &[Some(format.into())],
        ..RenderRecipe::fullscreen("Present", "FragmentMain")
    })
}

impl Present {
    /// Stretches the picture when the window has just got another size.
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        picture: &wgpu::TextureView,
        window: &wgpu::TextureView,
        format: wgpu::TextureFormat,
    ) -> Result<()> {
        let (_, pipeline) = match self.pipeline.take().filter(|(made, _)| *made == format) {
            Some(made) => self.pipeline.insert(made),
            None => self.pipeline.insert((format, pipeline_for(gpu, format)?)),
        };
        let group = pipeline.bind(gpu, &[("Picture", picture.into())])?;
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("present"),
            color_attachments: &[Some(color_attachment(window, Some(wgpu::Color::BLACK)))],
            ..Default::default()
        });
        pass.set_pipeline(&pipeline.pipeline);
        pass.set_bind_group(OWN_GROUP, &group, &[]);
        pass.draw(0..3, 0..1);
        Ok(())
    }
}
