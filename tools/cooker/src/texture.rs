//! Turns images into cooked textures with a mip chain, block-compressed when asked.

use std::io::Cursor;
use std::path::Path;
use std::sync::LazyLock;

use half::f16;
use image::codecs::hdr::HdrDecoder;
use image::{DynamicImage, ImageDecoder, ImageFormat, ImageReader, ImageResult, Limits};
use memchr::memmem;
use rayon::prelude::*;
use rustbcx::bc7decomp::ColorRgba;
use rustbcx::bc7e::{Bc7e, CompressBlockParams};
use rustbcx::rgbcx::{self, BC4_USE_MODE8_FLAG};

use crate::compression_cache::CompressionCache;
use crate::files::{self, CookedFile};
use crate::format::{self, AssetKind, Chunk, Cooked, PixelFormat, TextureHeader, chunk};
use crate::ies;
use crate::sidecar::parse_image_cook_sidecar;
use plana_asset::source_files::lower_extension;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::hash::mix_bits;
use plana_core::math::{Vec3, Vec4};
use plana_core::srgb;
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};

/// An HDR image of 16,384 x 8,192 pixels takes 1.5 GB.
const MOST_IMAGE_BYTES: u64 = 2 << 30;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum TextureSemantic {
    BaseColorSrgb,
    EmissiveSrgb,
    NormalMapLinear,
    LinearData,
    HdrEnvironment,
    /// Linear data whose channels have nothing to do with each other. BC7 holds one line of colors per block part,
    /// which turns such channels into visible squares, so they stay uncompressed.
    UnrelatedChannels,
}

#[derive(Clone)]
pub enum Pixels {
    Rgba8(Vec<u8>),
    Rgba32F(Vec<f32>),
}

#[derive(Clone)]
pub struct DecodedImage {
    pub width: u32,
    pub height: u32,
    pub pixels: Pixels,
}

fn image_limits() -> Limits {
    let mut limits = Limits::default();
    limits.max_alloc = Some(MOST_IMAGE_BYTES);
    limits
}

fn read_hdr(encoded: &[u8]) -> ImageResult<DynamicImage> {
    let decoder = HdrDecoder::new_nonstrict(encoded)?;
    image_limits().reserve(decoder.total_bytes())?;
    DynamicImage::from_decoder(decoder)
}

/// The decoder fills the missing part of a JPEG with grey and reports nothing.
fn is_cut_off_jpeg(encoded: &[u8]) -> bool {
    const START_OF_SCAN: [u8; 2] = [0xFF, 0xDA];
    const END_OF_IMAGE: [u8; 2] = [0xFF, 0xD9];
    let last_scan = memmem::rfind(encoded, &START_OF_SCAN).unwrap_or(0);
    memmem::find(&encoded[last_scan..], &END_OF_IMAGE).is_none()
}

/// Reads PNG, JPEG, TGA or HDR bytes, whatever the file is called.
pub(crate) fn read_image(encoded: &[u8]) -> Result<DynamicImage> {
    const NOT_AN_IMAGE: &str = "not a whole PNG, JPEG, TGA or HDR image";
    if encoded.is_empty() {
        bail!("the image is empty");
    }
    // A TGA has no mark at its start.
    let format = image::guess_format(encoded).unwrap_or(ImageFormat::Tga);
    if format == ImageFormat::Jpeg && is_cut_off_jpeg(encoded) {
        bail!("{NOT_AN_IMAGE}: the file is cut off");
    }
    let image = if format == ImageFormat::Hdr {
        read_hdr(encoded)
    } else {
        let mut reader = ImageReader::with_format(Cursor::new(encoded), format);
        reader.limits(image_limits());
        reader.decode()
    };
    image.map_err(|error| Error::invalid(format!("{NOT_AN_IMAGE}: {error}")))
}

/// Decodes PNG, JPEG, TGA or HDR bytes to four components a pixel.
pub fn decode_image(encoded: &[u8]) -> Result<DecodedImage> {
    let image = read_image(encoded)?;
    Ok(DecodedImage {
        width: image.width(),
        height: image.height(),
        pixels: match image {
            DynamicImage::ImageRgb32F(_) => Pixels::Rgba32F(image.into_rgba32f().into_raw()),
            _ => Pixels::Rgba8(image.into_rgba8().into_raw()),
        },
    })
}

fn linear_to_unorm_byte(value: f32) -> u8 {
    let scaled = value.clamp(0.0, 1.0) * 255.0;
    let whole = scaled as u8;
    whole + u8::from(scaled - f32::from(whole) >= 0.5)
}

fn to_half(value: f32) -> f16 {
    // A pixel that is not a number is black, and one past the largest half does not become infinite.
    let value = if value.is_nan() { 0.0 } else { value };
    f16::from_f32(value.clamp(f16::MIN.into(), f16::MAX.into()))
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Size {
    pub width: u32,
    pub height: u32,
}

impl Size {
    fn mip_count(self) -> u32 {
        self.width.max(self.height).ilog2() + 1
    }

    fn next_mip(self) -> Size {
        Size {
            width: (self.width / 2).max(1),
            height: (self.height / 2).max(1),
        }
    }

    fn component_count(self) -> usize {
        self.width as usize * self.height as usize * 4
    }
}

/// The texels of the larger image under one texel of the smaller one, along one axis; the ends may be cut texels.
struct TexelSpan {
    first: u32,
    end: u32,
    begin: f32,
    finish: f32,
}

impl TexelSpan {
    fn under(texel: u32, source_count: u32, count: u32) -> Self {
        let begin = (texel as f32 * source_count as f32) / count as f32;
        let finish = ((texel + 1) as f32 * source_count as f32) / count as f32;
        Self {
            first: begin.floor() as u32,
            end: source_count.min(finish.ceil() as u32),
            begin,
            finish,
        }
    }

    fn covered_part(&self, texel: u32) -> f32 {
        (((texel + 1) as f32).min(self.finish) - (texel as f32).max(self.begin)).max(0.0)
    }
}

/// Writes the area average of the larger image for each texel of the next mip, bands of rows at once. `read` gets the
/// offset of a texel's first component.
fn average_into_next_mip<T: Copy + Default + Send>(
    source: Size,
    next: Size,
    read: impl Fn(usize) -> Vec4 + Sync,
    pack: impl Fn(Vec4) -> [T; 4] + Sync,
) -> Vec<T> {
    const ROWS_PER_BAND: usize = 64;
    let halves = source.width == next.width * 2 && source.height == next.height * 2;
    let source_width = source.width as usize;
    let average_halved = |x: u32, y: u32| {
        let upper = (y as usize * 2 * source_width + x as usize * 2) * 4;
        let lower = upper + source_width * 4;
        (read(upper) + read(upper + 4) + read(lower) + read(lower + 4)) / 4.0
    };
    let average = |x: u32, y: u32| {
        let rows = TexelSpan::under(y, source.height, next.height);
        let columns = TexelSpan::under(x, source.width, next.width);
        let mut sum = Vec4::from([0.0; 4]);
        let mut weight_sum = 0.0;
        for source_y in rows.first..rows.end {
            for source_x in columns.first..columns.end {
                let weight = columns.covered_part(source_x) * rows.covered_part(source_y);
                sum += read((source_y as usize * source_width + source_x as usize) * 4) * weight;
                weight_sum += weight;
            }
        }
        sum / weight_sum
    };
    let mut pixels = vec![T::default(); next.component_count()];
    let row_length = next.width as usize * 4;
    pixels
        .par_chunks_mut(row_length * ROWS_PER_BAND)
        .enumerate()
        .for_each(|(band, rows)| {
            for (row, texels) in rows.chunks_exact_mut(row_length).enumerate() {
                let y = (band * ROWS_PER_BAND + row) as u32;
                for (x, texel) in (0..).zip(texels.as_chunks_mut::<4>().0) {
                    *texel = pack(if halves {
                        average_halved(x, y)
                    } else {
                        average(x, y)
                    });
                }
            }
        });
    pixels
}

/// An average of unit normals is shorter than one.
fn renormalize_packed_normal(packed: Vec4) -> Vec4 {
    const FLAT_NORMAL: Vec3 = Vec3 {
        x: 0.0,
        y: 0.0,
        z: 1.0,
    };
    let normal = packed.truncate() * 2.0 - Vec3::from([1.0; 3]);
    let length_squared = normal.dot(normal);
    let unit = if length_squared > 1e-8 {
        normal / length_squared.sqrt()
    } else {
        FLAT_NORMAL
    };
    (unit * 0.5 + Vec3::from([0.5; 3])).extend(packed.w)
}

fn downsample_rgba8(
    pixels: &[u8],
    source: Size,
    next: Size,
    is_srgb: bool,
    is_normal_map: bool,
) -> Vec<u8> {
    let unorm = |component: usize| f32::from(pixels[component]) / 255.0;
    let color = |component: usize| {
        if is_srgb {
            srgb::byte_to_linear(pixels[component])
        } else {
            unorm(component)
        }
    };
    let color_byte = |value: f32| {
        if is_srgb {
            srgb::linear_to_byte(value)
        } else {
            linear_to_unorm_byte(value)
        }
    };
    average_into_next_mip(
        source,
        next,
        |texel| {
            Vec4::from([
                color(texel),
                color(texel + 1),
                color(texel + 2),
                unorm(texel + 3),
            ])
        },
        |average| {
            let value = if is_normal_map {
                renormalize_packed_normal(average)
            } else {
                average
            };
            [
                color_byte(value.x),
                color_byte(value.y),
                color_byte(value.z),
                linear_to_unorm_byte(value.w),
            ]
        },
    )
}

fn downsample_rgba32f(pixels: &[f32], source: Size, next: Size) -> Vec<f32> {
    let read = |texel: usize| {
        Vec4::from([
            pixels[texel],
            pixels[texel + 1],
            pixels[texel + 2],
            pixels[texel + 3],
        ])
    };
    average_into_next_mip(source, next, read, |value| value.to_array())
}

fn is_block_format(format: PixelFormat) -> bool {
    matches!(
        format,
        PixelFormat::Bc5Unorm | PixelFormat::Bc7Unorm | PixelFormat::Bc7Srgb
    )
}

/// Encodes one row of blocks; texels past the edge repeat the last ones.
struct BlockRowEncoder<'a> {
    rgba8: &'a [u8],
    size: Size,
    first_row: usize,
}

impl BlockRowEncoder<'_> {
    fn texels(&self, block: usize) -> [[u8; 4]; 16] {
        let (width, height) = (self.size.width as usize, self.size.height as usize);
        std::array::from_fn(|texel| {
            let x = (block * BLOCK_TEXELS + texel % BLOCK_TEXELS).min(width - 1);
            let y = (self.first_row + texel / BLOCK_TEXELS).min(height - 1);
            let source = (y * width + x) * 4;
            std::array::from_fn(|channel| self.rgba8[source + channel])
        })
    }

    fn encode_bc5(&self, blocks: &mut [[u8; BLOCK_BYTES]]) {
        // The full search gains 0.3 dB more, for three times the time.
        const SEARCH_RADIUS: u32 = 3;
        for (index, block) in blocks.iter_mut().enumerate() {
            let texels = self.texels(index);
            let texels = texels.as_flattened();
            rgbcx::encode_bc5_hq(block, texels, 0, 1, 4, SEARCH_RADIUS, BC4_USE_MODE8_FLAG);
        }
    }

    fn encode_bc7(
        &self,
        blocks: &mut [[u8; BLOCK_BYTES]],
        encoder: Bc7e,
        settings: &CompressBlockParams,
    ) {
        for (index, block) in blocks.iter_mut().enumerate() {
            let texels = self.texels(index).map(ColorRgba::from);
            encoder.compress_block(block, &texels, settings);
        }
    }
}

const BLOCK_TEXELS: usize = 4;
const BLOCK_BYTES: usize = 16;

pub(crate) fn encode_blocks(rgba8: &[u8], size: Size, format: PixelFormat) -> Vec<u8> {
    let blocks_per_row = (size.width as usize).div_ceil(BLOCK_TEXELS);
    let row_count = (size.height as usize).div_ceil(BLOCK_TEXELS);
    let mut blocks = vec![[0; BLOCK_BYTES]; blocks_per_row * row_count];
    // Quality counts for every channel alike, because textures also hold data. `fast` and `veryfast` ruin a few images
    // with thin lines, such as a crosshair. `basic` without its last refinement and without the two modes that opaque
    // blocks seldom need takes 40% of its time and loses less than 0.5 dB.
    let mut bc7_settings = CompressBlockParams::basic(false);
    bc7_settings.uber_level = 0;
    bc7_settings.opaque_settings.use_mode[4] = false;
    bc7_settings.opaque_settings.use_mode[5] = false;
    let bc7_encoder = Bc7e::new();
    blocks
        .par_chunks_mut(blocks_per_row)
        .enumerate()
        .for_each(|(row, blocks)| {
            let encoder = BlockRowEncoder {
                rgba8,
                size,
                first_row: row * BLOCK_TEXELS,
            };
            if format == PixelFormat::Bc5Unorm {
                encoder.encode_bc5(blocks);
            } else {
                encoder.encode_bc7(blocks, bc7_encoder, &bc7_settings);
            }
        });
    blocks.into_flattened()
}

/// Names everything that goes into the compressed blocks of the images.
fn hash_compression_input(mips: &[EncodedMip], format: PixelFormat) -> Uuid {
    /// The version of the compressor, and what this build makes of a small picture, which other settings change.
    static COMPRESSOR: LazyLock<String> = LazyLock::new(|| {
        let mut packages = include_str!("../../../Cargo.lock").split("[[package]]");
        let version = packages.find(|package| package.contains("name = \"rustbcx\""));
        let size = Size {
            width: 64,
            height: 64,
        };
        let picture: Vec<u8> = (0..size.width * size.height)
            .flat_map(|texel| {
                let (x, y) = (texel % size.width, texel / size.width);
                let noise = mix_bits(texel.into()).to_le_bytes();
                match (x / 16 + y / 16) % 4 {
                    0 => [x * 4, y * 4, 255 - x * 4, 255].map(|value| value as u8),
                    1 => [noise[0], noise[1], noise[2], noise[3]],
                    2 => [if x % 5 == 0 { 255 } else { 0 }, 40, 40, 255],
                    _ => [200, noise[0] / 8, 90, (y * 4) as u8],
                }
            })
            .collect();
        let blocks = [PixelFormat::Bc7Unorm, PixelFormat::Bc5Unorm]
            .map(|format| format::content_hash(&encode_blocks(&picture, size, format)));
        format!("{version:?} {blocks:?}")
    });
    let mut input = format!("{} {format:?}", *COMPRESSOR);
    for EncodedMip { size, bytes } in mips {
        let pixels = format::content_hash(bytes);
        input += &format!(" {}x{} {pixels}", size.width, size.height);
    }
    format::content_hash(input.as_bytes())
}

/// The images in RGBA8 as blocks of 4 x 4 texels, taken from the cache when it has them.
pub fn compress_mips(
    mips: &[EncodedMip],
    format: PixelFormat,
    cache: Option<&CompressionCache>,
) -> Vec<EncodedMip> {
    let input = hash_compression_input(mips, format);
    let known = cache.and_then(|cache| cache.find(input));
    let blocks = known.unwrap_or_else(|| {
        let mips = mips.iter();
        let blocks: Vec<Vec<u8>> = mips
            .map(|mip| encode_blocks(&mip.bytes, mip.size, format))
            .collect();
        let blocks = blocks.concat();
        if let Some(Err(error)) = cache.map(|cache| cache.keep(input, &blocks)) {
            log::warn!("The next package compresses this texture again: {error}");
        }
        blocks
    });
    let mut rest = blocks.as_slice();
    let mut compressed = Vec::new();
    for EncodedMip { size, .. } in mips {
        let [width, height] = [size.width, size.height].map(|texels| texels as usize);
        let block_count = width.div_ceil(BLOCK_TEXELS) * height.div_ceil(BLOCK_TEXELS);
        let (of_mip, after) = rest.split_at(block_count * BLOCK_BYTES);
        compressed.push(EncodedMip {
            size: *size,
            bytes: of_mip.to_vec(),
        });
        rest = after;
    }
    compressed
}

/// Packs separate glTF occlusion (R) and metallic-roughness (G = roughness, B = metallic) images into one linear RGBA8
/// image. A missing image leaves its channels at one, so that the material's factors multiply cleanly.
pub fn combine_orm_images(
    occlusion: Option<&DecodedImage>,
    metallic_roughness: Option<&DecodedImage>,
) -> DecodedImage {
    let images = [occlusion, metallic_roughness];
    let width = images
        .iter()
        .flatten()
        .map(|image| image.width)
        .max()
        .unwrap_or(1)
        .max(1);
    let height = images
        .iter()
        .flatten()
        .map(|image| image.height)
        .max()
        .unwrap_or(1)
        .max(1);
    let mut pixels = vec![255_u8; width as usize * height as usize * 4];
    let mut copy_channel = |image: Option<&DecodedImage>, channel: usize| {
        let Some(DecodedImage {
            width: image_width,
            height: image_height,
            pixels: Pixels::Rgba8(source),
        }) = image
        else {
            return;
        };
        let scaled =
            |at: usize, count: u32, image_count: u32| at * image_count as usize / count as usize;
        for (y, row) in pixels.chunks_exact_mut(width as usize * 4).enumerate() {
            let source_row = scaled(y, height, *image_height) * *image_width as usize;
            for (x, texel) in row.as_chunks_mut::<4>().0.iter_mut().enumerate() {
                texel[channel] =
                    source[(source_row + scaled(x, width, *image_width)) * 4 + channel];
            }
        }
    };
    copy_channel(occlusion, 0);
    copy_channel(metallic_roughness, 1);
    copy_channel(metallic_roughness, 2);
    DecodedImage {
        width,
        height,
        pixels: Pixels::Rgba8(pixels),
    }
}

fn pixel_format(
    is_hdr: bool,
    is_srgb: bool,
    semantic: TextureSemantic,
    compress_blocks: bool,
) -> PixelFormat {
    match semantic {
        _ if is_hdr => PixelFormat::Rgba16Float,
        TextureSemantic::UnrelatedChannels => PixelFormat::Rgba8Unorm,
        TextureSemantic::NormalMapLinear if compress_blocks => PixelFormat::Bc5Unorm,
        _ => match (compress_blocks, is_srgb) {
            (false, false) => PixelFormat::Rgba8Unorm,
            (false, true) => PixelFormat::Rgba8Srgb,
            (true, false) => PixelFormat::Bc7Unorm,
            (true, true) => PixelFormat::Bc7Srgb,
        },
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct EncodedMip {
    pub size: Size,
    pub bytes: Vec<u8>,
}

fn encode_hdr_mips(image: &DecodedImage, mip_levels: u32) -> Vec<EncodedMip> {
    let mut size = Size {
        width: image.width,
        height: image.height,
    };
    let mut pixels = match &image.pixels {
        Pixels::Rgba32F(pixels) => pixels.clone(),
        Pixels::Rgba8(pixels) => pixels
            .iter()
            .map(|&byte| srgb::byte_to_linear(byte))
            .collect(),
    };
    let mut mips = Vec::new();
    for level in 1..=mip_levels {
        let bytes = pixels
            .iter()
            .flat_map(|&value| to_half(value).to_le_bytes())
            .collect();
        mips.push(EncodedMip { size, bytes });
        if level < mip_levels {
            let next = size.next_mip();
            pixels = downsample_rgba32f(&pixels, size, next);
            size = next;
        }
    }
    mips
}

fn encode_rgba8_mips(
    image: &DecodedImage,
    format: PixelFormat,
    is_srgb: bool,
    is_normal_map: bool,
    mip_levels: u32,
) -> Result<Vec<EncodedMip>> {
    let mut size = Size {
        width: image.width,
        height: image.height,
    };
    let mut pixels = match &image.pixels {
        Pixels::Rgba8(pixels) if pixels.len() == size.component_count() => pixels.clone(),
        _ => bail!("RGBA8 buffer size mismatch"),
    };
    let mut mips = Vec::new();
    for level in 1..=mip_levels {
        let next = size.next_mip();
        let next_pixels = (level < mip_levels)
            .then(|| downsample_rgba8(&pixels, size, next, is_srgb, is_normal_map));
        mips.push(EncodedMip {
            size,
            bytes: pixels,
        });
        pixels = next_pixels.unwrap_or_default();
        size = next;
    }
    Ok(if is_block_format(format) {
        compress_mips(&mips, format, CompressionCache::of_this_person())
    } else {
        mips
    })
}

fn is_opaque(pixels: &Pixels) -> bool {
    match pixels {
        Pixels::Rgba8(bytes) => bytes.as_chunks::<4>().0.iter().all(|texel| texel[3] == 255),
        Pixels::Rgba32F(_) => false,
    }
}

pub struct CookedTexture {
    pub cooked: Cooked,
    pub width: u32,
    pub height: u32,
}

pub fn cook_decoded_texture(
    image: &DecodedImage,
    semantic: TextureSemantic,
    source_hash: Uuid,
    has_mipmaps: bool,
    compress_blocks: bool,
) -> Result<CookedTexture> {
    let (width, height) = (image.width, image.height);
    if width == 0 || height == 0 {
        bail!("Invalid zero-sized source image");
    }
    let is_hdr =
        matches!(image.pixels, Pixels::Rgba32F(_)) || semantic == TextureSemantic::HdrEnvironment;
    let is_srgb = !is_hdr
        && matches!(
            semantic,
            TextureSemantic::BaseColorSrgb | TextureSemantic::EmissiveSrgb
        );
    let is_normal_map = semantic == TextureSemantic::NormalMapLinear;
    // Graphics cards take blocks only for images of whole blocks.
    let has_whole_blocks = [width, height]
        .iter()
        .all(|texels| texels.is_multiple_of(BLOCK_TEXELS as u32));
    let format = pixel_format(
        is_hdr,
        is_srgb,
        semantic,
        compress_blocks && has_whole_blocks,
    );
    let mip_levels = if has_mipmaps {
        Size { width, height }.mip_count()
    } else {
        1
    };
    let header = TextureHeader {
        width,
        height,
        array_layers: 1,
        mip_levels,
        pixel_format: format,
        is_cubemap: 0,
        is_normal_map: is_normal_map.into(),
        is_srgb: is_srgb.into(),
        is_opaque: is_opaque(&image.pixels).into(),
        reserved: [0; 2],
    };
    let mips = if is_hdr {
        encode_hdr_mips(image, mip_levels)
    } else {
        encode_rgba8_mips(image, format, is_srgb, is_normal_map, mip_levels)?
    };
    let mut chunks = vec![Chunk::new(
        chunk::TEXTURE_HEADER,
        bytemuck::bytes_of(&header),
    )];
    chunks.extend((0..).zip(&mips).map(|(level, mip)| Chunk {
        id: chunk::TEXTURE_MIP,
        param0: level,
        param1: (mip.size.width & 0xFFFF) | ((mip.size.height & 0xFFFF) << 16),
        payload: &mip.bytes,
    }));
    let kind = if semantic == TextureSemantic::HdrEnvironment {
        AssetKind::Environment
    } else {
        AssetKind::Texture
    };
    let cooked =
        format::serialize_container(kind, source_hash, &chunks).context("texture container")?;
    Ok(CookedTexture {
        cooked,
        width,
        height,
    })
}

fn read_image_semantic(image: &Path) -> Result<TextureSemantic> {
    let Some(text) = files::read_sidecar_of(image)? else {
        return Ok(TextureSemantic::BaseColorSrgb);
    };
    let sidecar =
        parse_image_cook_sidecar(&text).context(path_text(&files::sidecar_path_of(image)))?;
    Ok(if sidecar.unrelated_channels {
        TextureSemantic::UnrelatedChannels
    } else {
        TextureSemantic::BaseColorSrgb
    })
}

pub fn cook_image_source(
    source: &[u8],
    lower_extension: &str,
    semantic: TextureSemantic,
    compress_blocks: bool,
) -> Result<CookedTexture> {
    let source_hash = format::content_hash(source);
    if lower_extension != ".ies" {
        return cook_decoded_texture(
            &decode_image(source)?,
            semantic,
            source_hash,
            true,
            compress_blocks,
        );
    }
    let text = String::from_utf8_lossy(source);
    let image = ies::bake_ies_profile_image(&ies::parse_ies_profile(&text)?);
    cook_decoded_texture(
        &image,
        TextureSemantic::LinearData,
        source_hash,
        false,
        false,
    )
}

pub fn is_image_extension(lower_extension: &str) -> bool {
    [".png", ".jpg", ".jpeg", ".tga", ".hdr", ".ies"].contains(&lower_extension)
}

pub struct ImageCookSummary {
    pub key: String,
    pub width: u32,
    pub height: u32,
    pub file: CookedFile,
}

pub fn cook_image_file(
    input: &Path,
    output: &Path,
    key: Option<&str>,
    force: bool,
    compress_blocks: bool,
) -> Result<ImageCookSummary> {
    let key = files::choose_key(key, "textures", input)?;
    let source = read_file(input).context("cannot open image")?;
    let semantic = read_image_semantic(input)?;
    let extension = lower_extension(input);
    let texture = cook_image_source(&source, &extension, semantic, compress_blocks)
        .context(path_text(input))?;
    let file = files::write_cooked_asset(output, &key, AssetKind::Texture, &texture.cooked, force)?;
    Ok(ImageCookSummary {
        key,
        width: texture.width,
        height: texture.height,
        file,
    })
}

/// Fails with the code that callers give a file that is not there.
pub fn missing_file(path: &Path) -> Error {
    Error::new(
        ErrorCode::NotFound,
        format!("'{}' does not exist", path_text(path)),
    )
}
