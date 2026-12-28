//! Cubes of colors that the picture is looked up in.

use plana_rhi::Gpu;
use plana_rhi::wgpu;

use crate::settings::ColorLut;

pub struct ColorLuts {
    tony_mc_mapface: wgpu::TextureView,
    grading: Option<UploadedLut>,
}

struct UploadedLut {
    size: u32,
    revision: u64,
    view: wgpu::TextureView,
}

/// How the slices of a cube lie in the bytes of a file.
struct SliceLayout {
    slice_bytes: u64,
    row_bytes: u32,
}

const TEXEL_BYTES: u32 = 4;

fn upload_cube(
    gpu: &Gpu,
    label: &str,
    size: u32,
    format: wgpu::TextureFormat,
    bytes: &[u8],
    layout: &SliceLayout,
) -> wgpu::TextureView {
    let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size: wgpu::Extent3d {
            width: size,
            height: size,
            depth_or_array_layers: size,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D3,
        format,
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
            bytes,
            wgpu::TexelCopyBufferLayout {
                offset: u64::from(slice) * layout.slice_bytes,
                bytes_per_row: Some(layout.row_bytes),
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

fn upload_tony_mc_mapface(gpu: &Gpu) -> wgpu::TextureView {
    const SIZE: u32 = 48;
    const FILE: &[u8] = include_bytes!("../shaders/TonyMcMapface.dds");
    const CUBE_BYTES: usize = (SIZE * SIZE * SIZE * TEXEL_BYTES) as usize;
    const {
        let header_bytes = 148;
        assert!(FILE.len() == header_bytes + CUBE_BYTES);
    }
    let layout = SliceLayout {
        slice_bytes: u64::from(SIZE * SIZE * TEXEL_BYTES),
        row_bytes: SIZE * TEXEL_BYTES,
    };
    let bytes = &FILE[FILE.len() - CUBE_BYTES..];
    let format = wgpu::TextureFormat::Rgb9e5Ufloat;
    upload_cube(gpu, "tony mc mapface", SIZE, format, bytes, &layout)
}

fn upload_strip(gpu: &Gpu, lut: &ColorLut) -> wgpu::TextureView {
    let layout = SliceLayout {
        slice_bytes: u64::from(lut.size * TEXEL_BYTES),
        row_bytes: lut.size * lut.size * TEXEL_BYTES,
    };
    let format = wgpu::TextureFormat::Rgba8Unorm;
    let bytes = &lut.strip_rgba8;
    upload_cube(gpu, "color grading lut", lut.size, format, bytes, &layout)
}

fn is_whole(lut: &ColorLut) -> bool {
    let size = lut.size as usize;
    size >= 2 && lut.strip_rgba8.len() == size * size * size * TEXEL_BYTES as usize
}

impl ColorLuts {
    pub fn new(gpu: &Gpu) -> Self {
        Self {
            tony_mc_mapface: upload_tony_mc_mapface(gpu),
            grading: None,
        }
    }

    pub fn tony_mc_mapface(&self) -> &wgpu::TextureView {
        &self.tony_mc_mapface
    }

    /// Uploads the table only when it is another one than before.
    pub fn grading(&mut self, gpu: &Gpu, wanted: Option<&ColorLut>) -> Option<&wgpu::TextureView> {
        let wanted = wanted.filter(|lut| is_whole(lut))?;
        let is_wanted =
            |held: &UploadedLut| (held.size, held.revision) == (wanted.size, wanted.revision);
        let held = self.grading.take().filter(is_wanted);
        let held = held.unwrap_or_else(|| UploadedLut {
            size: wanted.size,
            revision: wanted.revision,
            view: upload_strip(gpu, wanted),
        });
        Some(&self.grading.insert(held).view)
    }
}
