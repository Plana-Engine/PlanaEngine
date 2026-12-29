//! Textures that materials name by their place in one table.

use plana_asset::format::PixelFormat;
use plana_asset::texture::Texture;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::srgb;
use plana_rhi::{BindResource, Gpu, GroupLayout, wgpu};
use rustc_hash::FxHashMap;

use crate::gpu_types::{CHECKER_SQUARES_PER_UV, TABLE_TEXTURE_COUNT};
use crate::uploads::{AssetInUse, Uploads};

/// One picture for each mip, the largest first, its rows without gaps. One that the GPU cannot hold is reported and
/// stays black.
pub fn create_texture(
    gpu: &Gpu,
    label: &str,
    size: (u32, u32),
    format: wgpu::TextureFormat,
    mips: &[&[u8]],
) -> wgpu::Texture {
    try_create_texture(gpu, label, size, format, mips).unwrap_or_else(|error| {
        log::error!("{label}: {error}");
        let block_bytes = format.block_copy_size(None).unwrap_or(0) as usize;
        let black = vec![0; block_bytes];
        make_texture(gpu, label, format.block_dimensions(), format, &[&black])
    })
}

/// As `create_texture`, for who has something better to show than black.
pub fn try_create_texture(
    gpu: &Gpu,
    label: &str,
    (width, height): (u32, u32),
    format: wgpu::TextureFormat,
    mips: &[&[u8]],
) -> Result<wgpu::Texture> {
    let most = gpu.device.limits().max_texture_dimension_2d;
    if mips.is_empty() || width.min(height) == 0 || width.max(height) > most {
        bail!(
            "{width}x{height} texels with {} mips cannot be uploaded; the graphics card takes 1 to {most} a side",
            mips.len()
        );
    }
    let (block_width, block_height) = format.block_dimensions();
    if !width.is_multiple_of(block_width) || !height.is_multiple_of(block_height) {
        bail!("{width}x{height} texels are no whole blocks of 4x4; cook it again with --force");
    }
    Ok(make_texture(gpu, label, (width, height), format, mips))
}

fn make_texture(
    gpu: &Gpu,
    label: &str,
    (width, height): (u32, u32),
    format: wgpu::TextureFormat,
    mips: &[&[u8]],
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

struct CachedTexture {
    asset: AssetInUse<Texture>,
    /// None until the texture is uploaded for the first time.
    index: Option<u32>,
    last_use: u64,
}

struct Places {
    /// A place without a texture shows white.
    views: Vec<Option<wgpu::TextureView>>,
    free: Vec<u32>,
    /// Made again only when a texture comes or goes or the sampler changes, as it holds thousands of them.
    group: Option<wgpu::BindGroup>,
    has_said_no_room: bool,
}

impl Places {
    fn has_room(&mut self) -> bool {
        let has_room = !self.free.is_empty() || self.views.len() < TABLE_TEXTURE_COUNT as usize;
        if !has_room && !self.has_said_no_room {
            log::warn!(
                "There is room for {TABLE_TEXTURE_COUNT} textures at a time; surfaces are drawn without the others"
            );
        }
        self.has_said_no_room = !has_room;
        has_room
    }

    /// Only while it `has_room`.
    fn find_free(&mut self) -> u32 {
        self.free.pop().unwrap_or_else(|| {
            self.views.push(None);
            self.views.len() as u32 - 1
        })
    }

    fn fill(&mut self, index: u32, texture: &wgpu::Texture) {
        self.views[index as usize] = Some(whole_view(texture));
        self.group = None;
    }

    fn clear(&mut self, index: u32) {
        self.views[index as usize] = None;
        self.free.push(index);
        self.group = None;
    }
}

pub struct TextureTable {
    places: Places,
    cached: FxHashMap<String, CachedTexture>,
    use_mark: u64,
}

impl TextureTable {
    pub fn new(gpu: &Gpu) -> Self {
        let pixel =
            |label, rgba: [u8; 4], format| create_texture(gpu, label, (1, 1), format, &[&rgba]);
        let (color, data) = (
            wgpu::TextureFormat::Rgba8UnormSrgb,
            wgpu::TextureFormat::Rgba8Unorm,
        );
        let checker = checker_mips();
        let checker: Vec<_> = checker.iter().map(Vec::as_slice).collect();
        let checker_size = (CHECKER_TEXELS, CHECKER_TEXELS);
        // In the order of `BuiltinTexture`.
        let textures = [
            pixel("white", [255; 4], color),
            pixel("black", [0, 0, 0, 255], color),
            pixel("flat normal", [128, 128, 255, 255], data),
            pixel("neutral orm", [255; 4], data),
            create_texture(gpu, "checker", checker_size, color, &checker),
        ];
        Self {
            places: Places {
                views: textures.iter().map(whole_view).map(Some).collect(),
                free: Vec::new(),
                group: None,
                has_said_no_room: false,
            },
            cached: FxHashMap::default(),
            use_mark: 0,
        }
    }

    /// Without those that are no assets.
    pub fn count(&self) -> usize {
        self.cached.len()
    }

    /// Warns when it says no.
    pub fn has_room(&mut self) -> bool {
        self.places.has_room()
    }

    /// Puts in a texture that is no asset. It stays until `remove`. None when the table is full.
    pub fn add(&mut self, texture: &wgpu::Texture) -> Option<u32> {
        if !self.places.has_room() {
            return None;
        }
        let index = self.places.find_free();
        self.places.fill(index, texture);
        Some(index)
    }

    pub fn remove(&mut self, index: u32) {
        self.places.clear(index);
    }

    pub fn mark_all_unused(&mut self) {
        self.use_mark += 1;
    }

    pub fn forget_group(&mut self) {
        self.places.group = None;
    }

    pub fn group(&mut self, gpu: &Gpu, layout: &GroupLayout) -> Result<wgpu::BindGroup> {
        let places = &mut self.places;
        if let Some(group) = &places.group {
            return Ok(group.clone());
        }
        let white = places.views[BuiltinTexture::White as usize].as_ref();
        let views: Vec<_> = places
            .views
            .iter()
            .filter_map(|view| view.as_ref().or(white))
            .collect();
        let textures = [("Textures", BindResource::Textures(&views))];
        let group = layout.bind(gpu, "textures", &textures)?;
        places.group = Some(group.clone());
        Ok(group)
    }

    /// The place of a texture; none while nothing of it is on the GPU. A texture whose file changed is shown as it was
    /// until the new one is there.
    pub fn find_or_load(&mut self, uploads: &mut Uploads<'_>, path: &str) -> Option<u32> {
        if !self.cached.contains_key(path) {
            let new = CachedTexture {
                asset: AssetInUse::new(uploads.assets, path),
                index: None,
                last_use: self.use_mark,
            };
            self.cached.insert(path.to_owned(), new);
        }
        let cached = self.cached.get_mut(path)?;
        cached.last_use = self.use_mark;
        cached.asset.update(uploads, path);
        if cached.asset.is_uploaded {
            return cached.index;
        }
        let Some(texture) = cached.asset.get() else {
            return cached.index;
        };
        let bytes = texture.mips.iter().map(|mip| mip.pixels.len()).sum();
        if !self.places.has_room() || !uploads.take(bytes) {
            return cached.index;
        }
        match upload(uploads.gpu, texture) {
            Ok(texture) => {
                let places = &mut self.places;
                let index = places.find_free();
                places.fill(index, &texture);
                if let Some(old) = cached.index.replace(index) {
                    places.clear(old);
                }
            }
            Err(error) => log::warn!("The texture '{path}' is not shown: {error}"),
        }
        cached.asset.is_uploaded = true;
        cached.index
    }

    /// Marks a texture as drawn, as something that stays on the GPU uses it.
    pub fn keep(&mut self, path: &str) {
        if let Some(cached) = self.cached.get_mut(path) {
            cached.last_use = self.use_mark;
        }
    }

    /// As `MeshCache::free_unused`.
    pub fn free_unused(&mut self, is_kept: impl Fn(&str) -> bool) -> usize {
        let before = self.cached.len();
        self.cached.retain(|path, cached| {
            let stays = cached.last_use == self.use_mark || is_kept(path);
            if let Some(index) = cached.index.filter(|_| !stays) {
                self.places.clear(index);
            }
            stays
        });
        before - self.cached.len()
    }
}

fn whole_view(texture: &wgpu::Texture) -> wgpu::TextureView {
    texture.create_view(&wgpu::TextureViewDescriptor::default())
}

fn texture_format(format: PixelFormat) -> wgpu::TextureFormat {
    match format {
        PixelFormat::Rgba8Unorm => wgpu::TextureFormat::Rgba8Unorm,
        PixelFormat::Rgba8Srgb => wgpu::TextureFormat::Rgba8UnormSrgb,
        PixelFormat::Rg16Float => wgpu::TextureFormat::Rg16Float,
        PixelFormat::Rgba16Float => wgpu::TextureFormat::Rgba16Float,
        PixelFormat::Rgba32Float => wgpu::TextureFormat::Rgba32Float,
        PixelFormat::Bc5Unorm => wgpu::TextureFormat::Bc5RgUnorm,
        PixelFormat::Bc7Unorm => wgpu::TextureFormat::Bc7RgbaUnorm,
        PixelFormat::Bc7Srgb => wgpu::TextureFormat::Bc7RgbaUnormSrgb,
    }
}

pub fn upload(gpu: &Gpu, texture: &Texture) -> Result<wgpu::Texture> {
    let header = &texture.header;
    let mips: Vec<_> = (0..header.mip_levels)
        .map_while(|level| {
            let has_place = |mip: &&plana_asset::texture::Mip| (mip.level, mip.layer) == (level, 0);
            Some(texture.mips.iter().find(has_place)?.pixels.as_slice())
        })
        .collect();
    if header.is_cubemap != 0 || header.array_layers != 1 {
        bail!("only flat textures can be on a surface");
    }
    try_create_texture(
        gpu,
        &texture.logical_path,
        (header.width, header.height),
        texture_format(header.pixel_format),
        &mips,
    )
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
