//! Textures that materials name by their place in one table.

use std::collections::{BTreeMap, BTreeSet};
use std::sync::Arc;

use plana_asset::format::PixelFormat;
use plana_asset::texture::{Mip, Texture};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::srgb;
use plana_rhi::{BindResource, Gpu, GroupLayout, StorageBuffer, wgpu};
use rustc_hash::FxHashMap;

use crate::gpu_types::{CHECKER_SQUARES_PER_UV, TABLE_TEXTURE_COUNT};
use crate::texture_detail::{DetailPlan, FirstMip, MipChoices, TextureNeed};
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
    check_size(gpu, (width, height), format, mips.len())?;
    Ok(make_texture(gpu, label, (width, height), format, mips))
}

fn check_size(
    gpu: &Gpu,
    (width, height): (u32, u32),
    format: wgpu::TextureFormat,
    mip_count: usize,
) -> Result<()> {
    let most = gpu.device.limits().max_texture_dimension_2d;
    if mip_count == 0 || width.min(height) == 0 || width.max(height) > most {
        bail!(
            "{width}x{height} texels with {mip_count} mips cannot be uploaded; the graphics card takes 1 to {most} a side"
        );
    }
    let (block_width, block_height) = format.block_dimensions();
    if !width.is_multiple_of(block_width) || !height.is_multiple_of(block_height) {
        bail!("{width}x{height} texels are no whole blocks of 4x4; cook it again with --force");
    }
    Ok(())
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

/// How much of a texture has to be on the GPU.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TextureDetail {
    /// All of it at once, as nobody knows how large it is shown.
    Whole,
    /// What `TextureTable::need` asks for, once `TextureTable::stream` has seen the needs of the whole frame.
    AsSeen,
}

/// A texture of an asset that has a place in the table. Several paths may name it.
struct PlacedTexture {
    texture: Arc<Texture>,
    choices: MipChoices,
    /// None until the next `stream`.
    current: Option<FirstMip>,
    frames_with_too_many: u32,
}

struct CachedTexture {
    asset: AssetInUse<Texture>,
    place: Option<u32>,
    last_use: u64,
}

#[derive(Default)]
struct Place {
    /// Shows white without one.
    view: Option<wgpu::TextureView>,
    /// The larger mips that are not on the GPU.
    left_out_mips: u32,
    /// The most that something in this frame asked for.
    pixels_per_uv: f32,
}

struct Places {
    list: Vec<Place>,
    free: Vec<u32>,
    /// Made again only when a texture comes or goes or the sampler changes, as it holds thousands of them.
    group: Option<wgpu::BindGroup>,
    left_out_mips: StorageBuffer<u32>,
    has_said_no_room: bool,
}

impl Places {
    fn has_room(&mut self) -> bool {
        let has_room = !self.free.is_empty() || self.list.len() < TABLE_TEXTURE_COUNT as usize;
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
            self.list.push(Place::default());
            self.list.len() as u32 - 1
        })
    }

    fn fill(&mut self, index: u32, texture: &wgpu::Texture, left_out_mips: u32) {
        let place = &mut self.list[index as usize];
        place.view = Some(whole_view(texture));
        place.left_out_mips = left_out_mips;
        self.group = None;
    }

    fn clear(&mut self, index: u32) {
        self.list[index as usize] = Place::default();
        self.free.push(index);
        self.group = None;
    }
}

pub struct TextureTable {
    places: Places,
    cached: FxHashMap<String, CachedTexture>,
    /// By their places.
    placed: BTreeMap<u32, PlacedTexture>,
    plan: DetailPlan,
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
        let place = |texture| Place {
            view: Some(whole_view(texture)),
            ..Place::default()
        };
        Self {
            places: Places {
                list: textures.iter().map(place).collect(),
                free: Vec::new(),
                group: None,
                left_out_mips: StorageBuffer::new(gpu, "left out mips"),
                has_said_no_room: false,
            },
            cached: FxHashMap::default(),
            placed: BTreeMap::new(),
            plan: DetailPlan::default(),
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
        self.places.fill(index, texture, 0);
        Some(index)
    }

    pub fn remove(&mut self, index: u32) {
        self.places.clear(index);
    }

    pub fn begin_frame(&mut self) {
        for place in &mut self.places.list {
            place.pixels_per_uv = 0.0;
        }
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
        let left_out: Vec<_> = (places.list.iter())
            .map(|place| place.left_out_mips)
            .collect();
        places.left_out_mips.write(gpu, &left_out);
        let white = places.list[BuiltinTexture::White as usize].view.as_ref();
        let views: Vec<_> = places
            .list
            .iter()
            .filter_map(|place| place.view.as_ref().or(white))
            .collect();
        let resources = [
            ("Textures", BindResource::Textures(&views)),
            (
                "LeftOutMips",
                BindResource::Buffer(&places.left_out_mips.buffer),
            ),
        ];
        let group = layout.bind(gpu, "textures", &resources)?;
        places.group = Some(group.clone());
        Ok(group)
    }

    /// The place of a texture; none while nothing of it is on the GPU. A texture whose file changed is shown as it was
    /// until the new one is there.
    pub fn find_or_load(
        &mut self,
        uploads: &mut Uploads<'_>,
        path: &str,
        detail: TextureDetail,
    ) -> Option<u32> {
        if !self.cached.contains_key(path) {
            let new = CachedTexture {
                asset: AssetInUse::new(uploads.assets, path),
                place: None,
                last_use: self.use_mark,
            };
            self.cached.insert(path.to_owned(), new);
        }
        let cached = self.cached.get_mut(path)?;
        cached.last_use = self.use_mark;
        cached.asset.update(uploads, path);
        if !cached.asset.is_uploaded
            && let Some(texture) = cached.asset.get().cloned()
        {
            let old = cached.place;
            let placed = self.place(uploads, texture, detail);
            if matches!(placed, Ok(None)) {
                return old;
            }
            let cached = self.cached.get_mut(path)?;
            cached.asset.is_uploaded = true;
            match placed {
                Ok(new) => cached.place = new,
                Err(error) => log::warn!("The texture '{path}' is not shown: {error}"),
            }
            if old.is_some() {
                self.clear_unnamed();
            }
        }
        let place = self.cached[path].place?;
        if detail == TextureDetail::Whole {
            self.need(place, f32::INFINITY);
        }
        Some(place)
    }

    /// The place that the texture has or gets. None while there is no room for it.
    fn place(
        &mut self,
        uploads: &mut Uploads<'_>,
        texture: Arc<Texture>,
        detail: TextureDetail,
    ) -> Result<Option<u32>> {
        let mut placed = self.placed.iter();
        if let Some((&place, _)) = placed.find(|(_, it)| Arc::ptr_eq(&it.texture, &texture)) {
            return Ok(Some(place));
        }
        let choices = mip_choices(uploads.gpu, &texture)?;
        let first = match detail {
            TextureDetail::Whole => self.plan.sharpest(&choices),
            TextureDetail::AsSeen => choices.coarsest(),
        };
        if !self.places.has_room() || !uploads.take(first.bytes as usize) {
            return Ok(None);
        }
        let place = self.places.find_free();
        let mut new = PlacedTexture {
            texture,
            choices,
            current: None,
            frames_with_too_many: 0,
        };
        if detail == TextureDetail::Whole {
            new.start_with(first, uploads.gpu, place, &mut self.places);
        }
        self.placed.insert(place, new);
        Ok(Some(place))
    }

    /// Frees the places of assets that no path names any more.
    fn clear_unnamed(&mut self) {
        let named = self.cached.values().filter_map(|cached| cached.place);
        let named: BTreeSet<_> = named.collect();
        for (place, _) in self
            .placed
            .extract_if(.., |place, _| !named.contains(place))
        {
            self.places.clear(place);
        }
    }

    /// Something in this frame shows the texture this large: one unit of its coordinates covers that many pixels.
    pub fn need(&mut self, place: u32, pixels_per_uv: f32) {
        if let Some(place) = self.places.list.get_mut(place as usize) {
            place.pixels_per_uv = place.pixels_per_uv.max(pixels_per_uv);
        }
    }

    /// What the textures of assets take on the GPU.
    pub fn streamed_bytes(&self) -> u64 {
        let current = self.placed.values().filter_map(|placed| placed.current);
        current.map(|first| first.bytes).sum()
    }

    /// Brings the mips that this frame needs and takes away those that nothing needs, so that all fit into the memory.
    /// Every texture that has a place is there afterwards, if only its smallest mips.
    pub fn stream(&mut self, uploads: &mut Uploads<'_>, available_bytes: u64) {
        /// Until mips that nothing needs are taken away.
        const LINGER_FRAMES: u32 = 60;
        let Self {
            places,
            placed,
            plan,
            ..
        } = self;
        for (&place, texture) in placed.iter_mut() {
            let has_too_many = texture.need(place, places).has_too_many();
            texture.frames_with_too_many = if has_too_many {
                texture.frames_with_too_many + 1
            } else {
                0
            };
        }
        let needs: Vec<_> = placed
            .iter()
            .map(|(&place, texture)| TextureNeed {
                lingers: texture.frames_with_too_many <= LINGER_FRAMES,
                ..texture.need(place, places)
            })
            .collect();
        let chosen = plan.choose(&needs, available_bytes);
        let mut changes: Vec<_> = placed
            .iter_mut()
            .zip(chosen)
            .filter(|((_, texture), first)| texture.current != Some(*first))
            .collect();
        // First what makes room, then what is missing, then what is most blurred.
        changes.sort_by_key(|((_, texture), first)| {
            let missing = texture.current.map(|current| {
                let has_too_many = current.mip < first.mip;
                (!has_too_many, first.mip.wrapping_sub(current.mip))
            });
            match missing {
                Some((false, _)) => (0, 0),
                None => (1, 0),
                Some((true, mips)) => (2, mips),
            }
        });
        for ((&place, texture), first) in changes {
            let coarsest = texture.choices.coarsest();
            // `find_or_load` has counted the smallest mips.
            let counted = texture.current.map_or(coarsest.bytes, |_| 0);
            let bytes = (first.bytes - counted) as usize;
            if bytes == 0 || uploads.take(bytes) {
                texture.start_with(first, uploads.gpu, place, places);
            } else if texture.current.is_none() {
                texture.start_with(coarsest, uploads.gpu, place, places);
            }
        }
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
        self.cached
            .retain(|path, cached| cached.last_use == self.use_mark || is_kept(path));
        self.clear_unnamed();
        before - self.cached.len()
    }
}

impl PlacedTexture {
    fn need(&self, place: u32, places: &Places) -> TextureNeed<'_> {
        TextureNeed {
            choices: &self.choices,
            pixels_per_uv: places.list[place as usize].pixels_per_uv,
            current: self.current,
            lingers: false,
        }
    }

    fn start_with(&mut self, first: FirstMip, gpu: &Gpu, place: u32, places: &mut Places) {
        let texture = upload(gpu, &self.texture, first.mip);
        places.fill(place, &texture, first.mip);
        self.current = Some(first);
        self.frames_with_too_many = 0;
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

/// From the largest mip on, as far as there are some without a gap.
fn mips_of(texture: &Texture) -> Vec<&Mip> {
    (0..texture.header.mip_levels)
        .map_while(|level| {
            let has_place = |mip: &&Mip| (mip.level, mip.layer) == (level, 0);
            texture.mips.iter().find(has_place)
        })
        .collect()
}

/// Fails for a texture that no surface can show.
pub fn mip_choices(gpu: &Gpu, texture: &Texture) -> Result<MipChoices> {
    let header = &texture.header;
    if header.is_cubemap != 0 || header.array_layers != 1 {
        bail!("only flat textures can be on a surface");
    }
    let format = texture_format(header.pixel_format);
    let mips = mips_of(texture);
    check_size(gpu, (header.width, header.height), format, mips.len())?;
    let size = |mip: &&Mip| (mip.width, mip.height, mip.pixels.len());
    let sizes: Vec<_> = mips.iter().map(size).collect();
    Ok(MipChoices::new(&sizes, format.block_dimensions()))
}

/// Without the mips larger than the first one. Only for what has `mip_choices`.
pub fn upload(gpu: &Gpu, texture: &Texture, first_mip: u32) -> wgpu::Texture {
    let mips = &mips_of(texture)[first_mip as usize..];
    let pixels: Vec<_> = mips.iter().map(|mip| mip.pixels.as_slice()).collect();
    create_texture(
        gpu,
        &texture.logical_path,
        (mips[0].width, mips[0].height),
        texture_format(texture.header.pixel_format),
        &pixels,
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
