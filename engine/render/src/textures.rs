//! Textures that materials name by their place in one table.

use plana_core::error::Result;
use plana_core::srgb;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, GroupLayout};

use crate::gpu_types::CHECKER_SQUARES_PER_UV;

/// One picture for each mip, the largest first, its rows without gaps.
pub fn create_texture(
    gpu: &Gpu,
    label: &str,
    (width, height): (u32, u32),
    format: wgpu::TextureFormat,
    mips: &[Vec<u8>],
) -> wgpu::Texture {
    let size = wgpu::Extent3d {
        width,
        height,
        depth_or_array_layers: 1,
    };
    let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size,
        mip_level_count: mips.len() as u32,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
        texture_binding_view_dimension: None,
    });
    for (mip, bytes) in (0..).zip(mips) {
        write_mip(gpu, &texture, mip, bytes);
    }
    texture
}

pub fn write_mip(gpu: &Gpu, texture: &wgpu::Texture, mip: u32, bytes: &[u8]) {
    let format = texture.format();
    let (block_width, block_height) = format.block_dimensions();
    let block_bytes = format.block_copy_size(None).unwrap_or(0);
    let size = texture
        .size()
        .mip_level_size(mip, wgpu::TextureDimension::D2)
        .physical_size(format);
    gpu.queue.write_texture(
        wgpu::TexelCopyTextureInfo {
            mip_level: mip,
            ..texture.as_image_copy()
        },
        bytes,
        wgpu::TexelCopyBufferLayout {
            offset: 0,
            bytes_per_row: Some(size.width / block_width * block_bytes),
            rows_per_image: Some(size.height / block_height),
        },
        size,
    );
}

/// Places of the textures that the engine makes itself.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BuiltinTexture {
    White,
    Black,
    FlatNormal,
    NeutralOrm,
    Checker,
}

pub struct TextureTable {
    views: Vec<wgpu::TextureView>,
    /// Made again only when a texture comes or goes, as it holds thousands of them.
    group: Option<wgpu::BindGroup>,
}

impl TextureTable {
    pub fn new(gpu: &Gpu) -> Self {
        let pixel = |label, rgba: [u8; 4], format| {
            create_texture(gpu, label, (1, 1), format, &[rgba.to_vec()])
        };
        let (color, data) = (
            wgpu::TextureFormat::Rgba8UnormSrgb,
            wgpu::TextureFormat::Rgba8Unorm,
        );
        let checker = checker_mips();
        let checker_size = (CHECKER_TEXELS, CHECKER_TEXELS);
        // In the order of `BuiltinTexture`.
        let textures = [
            pixel("white", [255; 4], color),
            pixel("black", [0, 0, 0, 255], color),
            pixel("flat normal", [128, 128, 255, 255], data),
            pixel("neutral orm", [255; 4], data),
            create_texture(gpu, "checker", checker_size, color, &checker),
        ];
        let view =
            |texture: &wgpu::Texture| texture.create_view(&wgpu::TextureViewDescriptor::default());
        Self {
            views: textures.iter().map(view).collect(),
            group: None,
        }
    }

    pub fn group(&mut self, gpu: &Gpu, layout: &GroupLayout) -> Result<wgpu::BindGroup> {
        if let Some(group) = &self.group {
            return Ok(group.clone());
        }
        let views: Vec<_> = self.views.iter().collect();
        let textures = [("Textures", BindResource::Textures(&views))];
        let group = layout.bind(gpu, "textures", &textures)?;
        self.group = Some(group.clone());
        Ok(group)
    }
}

const CHECKER_TEXELS: u32 = 512;

/// Averaged as light, or the pattern would grow darker with the distance.
fn checker_mips() -> Vec<Vec<u8>> {
    const SQUARE_TEXELS: u32 = CHECKER_TEXELS / CHECKER_SQUARES_PER_UV;
    const SHADES: [u8; 2] = [245, 172];
    let mut size = CHECKER_TEXELS;
    let mut light: Vec<f32> = (0..size * size)
        .map(|texel| (texel % size / SQUARE_TEXELS + texel / size / SQUARE_TEXELS) % 2)
        .map(|square| srgb::byte_to_linear(SHADES[square as usize]))
        .collect();
    let mut mips = Vec::new();
    loop {
        let rgba = |&light: &f32| {
            let shade = srgb::linear_to_byte(light);
            [shade, shade, shade, 255]
        };
        mips.push(light.iter().flat_map(rgba).collect());
        if size == 1 {
            return mips;
        }
        let half = size / 2;
        let row = |texel: u32| (texel / half * 2 * size + texel % half * 2) as usize;
        light = (0..half * half)
            .map(row)
            .map(|at| (at, at + size as usize))
            .map(|(a, b)| 0.25 * (light[a] + light[a + 1] + light[b] + light[b + 1]))
            .collect();
        size = half;
    }
}
