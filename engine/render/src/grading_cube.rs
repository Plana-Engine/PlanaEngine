//! The cube of colors that color grading looks the picture up in.

use plana_rhi::Gpu;
use plana_rhi::wgpu;

use crate::settings::ColorLut;

#[derive(Default)]
pub struct GradingCube {
    uploaded: Option<UploadedLut>,
}

struct UploadedLut {
    size: u32,
    revision: u64,
    view: wgpu::TextureView,
}

const TEXEL_BYTES: u32 = 4;

/// The slices of the cube lie side by side in the strip.
fn upload_strip(gpu: &Gpu, lut: &ColorLut) -> wgpu::TextureView {
    let size = lut.size;
    let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
        label: Some("color grading lut"),
        size: wgpu::Extent3d {
            width: size,
            height: size,
            depth_or_array_layers: size,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D3,
        format: wgpu::TextureFormat::Rgba8Unorm,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
        texture_binding_view_dimension: None,
    });
    for slice in 0..size {
        gpu.queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                origin: wgpu::Origin3d {
                    z: slice,
                    ..Default::default()
                },
                ..texture.as_image_copy()
            },
            &lut.strip_rgba8,
            wgpu::TexelCopyBufferLayout {
                offset: u64::from(slice * size * TEXEL_BYTES),
                bytes_per_row: Some(size * size * TEXEL_BYTES),
                rows_per_image: None,
            },
            wgpu::Extent3d {
                width: size,
                height: size,
                depth_or_array_layers: 1,
            },
        );
    }
    texture.create_view(&wgpu::TextureViewDescriptor::default())
}

fn is_whole(lut: &ColorLut) -> bool {
    let size = lut.size as usize;
    size >= 2 && lut.strip_rgba8.len() == size * size * size * TEXEL_BYTES as usize
}

impl GradingCube {
    /// Uploads the table only when it is another one than before.
    pub fn view_of(&mut self, gpu: &Gpu, wanted: Option<&ColorLut>) -> Option<&wgpu::TextureView> {
        let wanted = wanted.filter(|lut| is_whole(lut))?;
        let is_wanted =
            |held: &UploadedLut| (held.size, held.revision) == (wanted.size, wanted.revision);
        let held = self.uploaded.take().filter(is_wanted);
        let held = held.unwrap_or_else(|| UploadedLut {
            size: wanted.size,
            revision: wanted.revision,
            view: upload_strip(gpu, wanted),
        });
        Some(&self.uploaded.insert(held).view)
    }
}
