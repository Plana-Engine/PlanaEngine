//! What the UI draws with beside its own triangles: letters, images and the pictures of videos.

use plana_asset::format::PixelFormat;
use plana_asset::texture::Texture;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::hash::FastMap;
use plana_core::ui_draw::NO_TEXTURE;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RenderPipeline};

use crate::textures::{create_texture, write_mip};

struct UiTexture {
    view: wgpu::TextureView,
    size: (u32, u32),
}

/// The textures that one draw reads.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct UiTextureSet {
    pub picture: u32,
    pub chroma_blue: u32,
    pub chroma_red: u32,
}

pub struct UiTextures {
    textures: FastMap<u32, UiTexture>,
    /// A number is never given twice, so an old one shows no other texture.
    next: u32,
    groups: FastMap<UiTextureSet, wgpu::BindGroup>,
}

/// The finished picture of the scene, which the tools show in their window.
pub const SCENE_PICTURE: u32 = 0;

impl UiTextures {
    pub fn new(gpu: &Gpu) -> Self {
        let white = create_texture(
            gpu,
            "ui white",
            (1, 1),
            wgpu::TextureFormat::Rgba8Unorm,
            &[vec![255; 4]],
        );
        let mut textures = Self {
            textures: FastMap::default(),
            next: SCENE_PICTURE + 1,
            groups: FastMap::default(),
        };
        textures.set(NO_TEXTURE, &white);
        textures
    }

    pub fn set(&mut self, number: u32, texture: &wgpu::Texture) {
        let texture = UiTexture {
            view: texture.create_view(&wgpu::TextureViewDescriptor::default()),
            size: (texture.width(), texture.height()),
        };
        self.textures.insert(number, texture);
        self.groups.clear();
    }

    fn add(&mut self, texture: &wgpu::Texture) -> u32 {
        let number = self.next;
        self.next += 1;
        self.set(number, texture);
        number
    }

    /// Of one channel, black until something is written.
    pub fn add_grey(&mut self, gpu: &Gpu, size: (u32, u32)) -> u32 {
        let black = vec![0; size.0 as usize * size.1 as usize];
        let format = wgpu::TextureFormat::R8Unorm;
        self.add(&create_texture(gpu, "ui grey", size, format, &[black]))
    }

    pub fn write_grey(&self, gpu: &Gpu, number: u32, pixels: &[u8]) -> Result<()> {
        let Some(texture) = self.textures.get(&number) else {
            bail!("There is no UI texture {number}.");
        };
        let texel_count = texture.size.0 as usize * texture.size.1 as usize;
        if pixels.len() != texel_count {
            bail!(
                "UI texture {number} has {texel_count} pixels, not {}.",
                pixels.len()
            );
        }
        write_mip(gpu, texture.view.texture(), 0, pixels);
        Ok(())
    }

    /// Without its smaller mips, as the UI shows images near their own size.
    pub fn add_image(&mut self, gpu: &Gpu, image: &Texture) -> Result<u32> {
        // The UI blends colors as they are stored, so an sRGB image is read without conversion.
        let format = match image.header.pixel_format {
            PixelFormat::Rgba8Unorm | PixelFormat::Rgba8Srgb => wgpu::TextureFormat::Rgba8Unorm,
            PixelFormat::Bc7Unorm | PixelFormat::Bc7Srgb => wgpu::TextureFormat::Bc7RgbaUnorm,
            other => bail!("{}: the UI cannot show {other:?}.", image.logical_path),
        };
        let largest = |mip: &&plana_asset::texture::Mip| (mip.level, mip.layer) == (0, 0);
        let Some(mip) = image.mips.iter().find(largest) else {
            bail!("{} has no pixels.", image.logical_path);
        };
        let size = (image.header.width, image.header.height);
        let pixels = std::slice::from_ref(&mip.pixels);
        Ok(self.add(&create_texture(
            gpu,
            &image.logical_path,
            size,
            format,
            pixels,
        )))
    }

    pub fn remove(&mut self, number: u32) {
        self.textures.remove(&number);
        self.groups.clear();
    }

    /// `None` when one of the textures is gone.
    pub fn group(
        &mut self,
        gpu: &Gpu,
        pipeline: &RenderPipeline,
        set: UiTextureSet,
    ) -> Result<Option<wgpu::BindGroup>> {
        if let Some(group) = self.groups.get(&set) {
            return Ok(Some(group.clone()));
        }
        let view = |number| self.textures.get(&number).map(|texture| &texture.view);
        let (Some(picture), Some(chroma_blue), Some(chroma_red)) = (
            view(set.picture),
            view(set.chroma_blue),
            view(set.chroma_red),
        ) else {
            return Ok(None);
        };
        let reads = [
            ("Picture", BindResource::Texture(picture)),
            ("ChromaBlue", BindResource::Texture(chroma_blue)),
            ("ChromaRed", BindResource::Texture(chroma_red)),
        ];
        let group = pipeline.bind(gpu, 3, &reads)?;
        self.groups.insert(set, group.clone());
        Ok(Some(group))
    }
}
