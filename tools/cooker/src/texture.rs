//! Turns images into cooked textures with a mip chain, block-compressed when asked.

use rayon::prelude::*;
use std::path::Path;

use crate::files::{self, CookedFile};
use crate::format::{self, AssetKind, Chunk, Cooked, PixelFormat, TextureHeader, chunk};
use crate::ies;
pub use crate::native::DecodedPixels as Pixels;
use crate::{native, srgb};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{Vec3, Vec4, max, min};
use plana_core::reader::JsonObjectReader;
use plana_core::uuid::Uuid;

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
pub struct DecodedImage {
    pub width: u32,
    pub height: u32,
    pub pixels: Pixels,
}

pub fn decode_image(encoded: &[u8]) -> Result<DecodedImage> {
    let (width, height, pixels) = native::decode_image(encoded)?;
    Ok(DecodedImage {
        width,
        height,
        pixels,
    })
}

fn linear_to_unorm_byte(value: f32) -> u8 {
    let scaled = min(max(value, 0.0), 1.0) * 255.0;
    let whole = scaled as u8;
    whole + u8::from(scaled - f32::from(whole) >= 0.5)
}

fn float32_to_float16(value: f32) -> u16 {
    if value.is_nan() {
        return 0;
    }
    let bits = value.to_bits();
    let sign = (bits >> 16) & 0x8000;
    let exponent = ((bits >> 23) & 0xFF) as i32 - 127 + 15;
    let mantissa = bits & 0x007F_FFFF;
    let half = match exponent {
        ..-10 => sign,
        -10..=0 => sign | (((mantissa | 0x0080_0000) >> (1 - exponent)) >> 13),
        1..31 => sign | ((exponent as u32) << 10) | (mantissa >> 13),
        31.. => sign | 0x7BFF,
    };
    half as u16
}

#[derive(Clone, Copy)]
struct Size {
    width: u32,
    height: u32,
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
        max(
            min((texel + 1) as f32, self.finish) - max(texel as f32, self.begin),
            0.0,
        )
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
    let normal = packed.xyz() * 2.0 - Vec3::from([1.0; 3]);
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
    average_into_next_mip(source, next, read, Vec4::to_array)
}

fn is_block_format(format: PixelFormat) -> bool {
    matches!(
        format,
        PixelFormat::Bc5Unorm | PixelFormat::Bc7Unorm | PixelFormat::Bc7Srgb
    )
}

fn encode_blocks(rgba8: &[u8], size: Size, format: PixelFormat) -> Result<Vec<u8>> {
    const BLOCK_TEXELS: usize = 4;
    const BLOCK_BYTES: usize = 16;
    let (width, height) = (size.width as usize, size.height as usize);
    let blocks_per_row = width.div_ceil(BLOCK_TEXELS);
    let mut blocks = vec![0; blocks_per_row * height.div_ceil(BLOCK_TEXELS) * BLOCK_BYTES];
    let failure = std::sync::Mutex::new(None);
    blocks
        .par_chunks_mut(blocks_per_row * BLOCK_BYTES)
        .enumerate()
        .for_each(|(block_row, out)| {
            let first_row = block_row * BLOCK_TEXELS;
            if format == PixelFormat::Bc5Unorm {
                let end_row = (first_row + BLOCK_TEXELS).min(height);
                if let Err(error) = native::encode_bc5(
                    &rgba8[first_row * width * 4..end_row * width * 4],
                    width,
                    out,
                ) {
                    failure
                        .lock()
                        .unwrap_or_else(std::sync::PoisonError::into_inner)
                        .get_or_insert(error);
                }
                return;
            }
            // Texels past the edge repeat the last ones.
            let texels: Vec<[u8; 64]> = (0..blocks_per_row)
                .map(|block| {
                    let mut texels = [0; 64];
                    for (texel, out) in texels.as_chunks_mut::<4>().0.iter_mut().enumerate() {
                        let x = (block * BLOCK_TEXELS + texel % BLOCK_TEXELS).min(width - 1);
                        let y = (first_row + texel / BLOCK_TEXELS).min(height - 1);
                        let source = (y * width + x) * 4;
                        out.copy_from_slice(&rgba8[source..source + 4]);
                    }
                    texels
                })
                .collect();
            native::encode_bc7(&texels, out);
        });
    failure
        .into_inner()
        .unwrap_or_else(std::sync::PoisonError::into_inner)
        .map_or(Ok(blocks), Err)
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

struct EncodedMip {
    size: Size,
    bytes: Vec<u8>,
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
            .flat_map(|&value| float32_to_float16(value).to_le_bytes())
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
        let bytes = if is_block_format(format) {
            encode_blocks(&pixels, size, format)?
        } else {
            pixels
        };
        mips.push(EncodedMip { size, bytes });
        pixels = next_pixels.unwrap_or_default();
        size = next;
    }
    Ok(mips)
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
    generate_mipmaps: bool,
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
    let format = pixel_format(is_hdr, is_srgb, semantic, compress_blocks);
    let mip_levels = if generate_mipmaps {
        Size { width, height }.mip_count()
    } else {
        1
    };
    let header = TextureHeader {
        width,
        height,
        array_layers: 1,
        mip_levels,
        pixel_format: format as u8,
        is_cubemap: 0,
        is_normal_map: is_normal_map.into(),
        is_srgb: is_srgb.into(),
        reserved: [0; 3],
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
    let unrelated = parse_image_cook_sidecar(&text)
        .context(files::path_text(&files::sidecar_path_of(image)))?;
    Ok(if unrelated {
        TextureSemantic::UnrelatedChannels
    } else {
        TextureSemantic::BaseColorSrgb
    })
}

/// `<image file>.cook.json`: whether the channels of a standalone image have nothing to do with each other.
pub fn parse_image_cook_sidecar(text: &[u8]) -> Result<bool> {
    let root = Json::parse(text).context("not valid JSON")?;
    let mut reader = JsonObjectReader::new(&root, "image cook sidecar");
    let mut unrelated_channels = false;
    reader.read("unrelated_channels", &mut unrelated_channels);
    reader.finish()?;
    Ok(unrelated_channels)
}

pub fn cook_image_source(
    source: &[u8],
    lower_extension: &str,
    semantic: TextureSemantic,
    generate_mipmaps: bool,
    compress_blocks: bool,
) -> Result<CookedTexture> {
    let source_hash = format::content_hash(source);
    if lower_extension != ".ies" {
        return cook_decoded_texture(
            &decode_image(source)?,
            semantic,
            source_hash,
            generate_mipmaps,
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
    key: &str,
    generate_mipmaps: bool,
    force: bool,
    compress_blocks: bool,
) -> Result<ImageCookSummary> {
    if !key.is_empty() {
        files::check_content_root(key)?;
    }
    let source = files::read_file(input).context("cannot open image")?;
    let semantic = read_image_semantic(input)?;
    let extension = files::lower_extension(input);
    let texture = cook_image_source(
        &source,
        &extension,
        semantic,
        generate_mipmaps,
        compress_blocks,
    )
    .context(files::path_text(input))?;
    let key = if key.is_empty() {
        format!("engine://textures/{}", files::file_name_text(input))
    } else {
        key.to_owned()
    };
    let file = files::write_cooked_asset(output, &key, AssetKind::Texture, &texture.cooked, force)?;
    Ok(ImageCookSummary {
        key,
        width: texture.width,
        height: texture.height,
        file,
    })
}

/// An image that a model or a material names, with the hash of its file.
pub fn cook_texture_bytes(
    encoded: &[u8],
    semantic: TextureSemantic,
    generate_mipmaps: bool,
) -> Result<CookedTexture> {
    let hash = format::content_hash(encoded);
    cook_decoded_texture(
        &decode_image(encoded)?,
        semantic,
        hash,
        generate_mipmaps,
        false,
    )
}

/// Fails with the code that callers give a file that is not there.
pub fn missing_file(path: &Path) -> Error {
    Error::new(
        ErrorCode::NotFound,
        format!("'{}' does not exist", files::path_text(path)),
    )
}
