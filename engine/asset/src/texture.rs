//! A texture as it is loaded.

use crate::format::{AssetKind, Container, TextureHeader, chunk};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::uuid::Uuid;

#[derive(Clone, Debug)]
pub struct Mip {
    pub level: u32,
    pub layer: u32,
    pub width: u32,
    pub height: u32,
    pub pixels: Vec<u8>,
}

#[derive(Clone, Debug)]
pub struct Texture {
    pub logical_path: String,
    /// `None` for one that was not read from a cooked file.
    pub content_hash: Option<Uuid>,
    pub header: TextureHeader,
    pub mips: Vec<Mip>,
}

impl Texture {
    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::Texture, AssetKind::Environment])?;
        let header: TextureHeader = container.record(chunk::TEXTURE_HEADER)?;
        let is_usable = (1..=65535).contains(&header.width)
            && (1..=65535).contains(&header.height)
            && (1..=32).contains(&header.mip_levels)
            && (1..=2048).contains(&header.array_layers);
        if !is_usable {
            bail!("the texture size, mip count or layer count is out of range");
        }
        let mut mips = Vec::new();
        for entry in container
            .chunks
            .iter()
            .filter(|entry| entry.chunk_id == chunk::TEXTURE_MIP)
        {
            let (level, layer) = (entry.param0 & 0xFFFF, entry.param0 >> 16);
            let size_at = |size: u32| size.checked_shr(level).unwrap_or(0).max(1);
            let (width, height) = (size_at(header.width), size_at(header.height));
            let (named_width, named_height) = (entry.param1 & 0xFFFF, entry.param1 >> 16);
            let pixels = container.payload(entry).unwrap_or_default();
            if level >= header.mip_levels
                || layer >= header.array_layers
                || (named_width != 0 && named_width != width)
                || (named_height != 0 && named_height != height)
                || pixels.len() as u64 != header.pixel_format.mip_bytes(width, height)
            {
                bail!("mip {level} of layer {layer} does not match the texture header");
            }
            mips.push(Mip {
                level,
                layer,
                width,
                height,
                pixels: pixels.to_vec(),
            });
        }
        if mips.is_empty() {
            bail!("the texture has no mip chunks");
        }
        Ok(Self {
            logical_path: logical_path.to_owned(),
            content_hash: Some(container.content_hash()),
            header,
            mips,
        })
    }
}
