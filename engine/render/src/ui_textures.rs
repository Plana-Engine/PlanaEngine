//! What the UI draws with beside its own triangles: letters, images and the pictures of videos.

use plana_asset::format::PixelFormat;
use plana_asset::texture::Texture;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::ui_draw::NO_TEXTURE;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RenderPipeline};
use rustc_hash::FxHashMap;

use crate::textures::{create_texture, try_create_texture, write_mip};

struct UiTexture {
    view: wgpu::TextureView,
    is_opaque: bool,
}

impl UiTexture {
    fn fits(&self, size: (u32, u32), format: wgpu::TextureFormat) -> bool {
        let texture = self.view.texture();
        (texture.width(), texture.height()) == size && texture.format() == format
    }
}

/// The textures that one draw reads.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct UiTextureSet {
    pub picture: u32,
    pub chroma_blue: u32,
    pub chroma_red: u32,
}

/// By the numbers that a `UiDrawList` names them with.
pub struct UiTextures {
    textures: FxHashMap<u32, UiTexture>,
    groups: FxHashMap<UiTextureSet, wgpu::BindGroup>,
}

/// The finished picture of the scene, which the tools show in their window. Other textures have larger numbers.
pub const SCENE_PICTURE: u32 = 0;

impl UiTextures {
    pub fn new(gpu: &Gpu) -> Self {
        let white = create_texture(
            gpu,
            "ui white",
            (1, 1),
            wgpu::TextureFormat::Rgba8Unorm,
            &[&[255; 4]],
        );
        let mut textures = Self {
            textures: FxHashMap::default(),
            groups: FxHashMap::default(),
        };
        textures.set(NO_TEXTURE, &white, true);
        textures
    }

    pub fn set(&mut self, number: u32, texture: &wgpu::Texture, is_opaque: bool) {
        let texture = UiTexture {
            is_opaque,
            view: texture.create_view(&wgpu::TextureViewDescriptor::default()),
        };
        self.textures.insert(number, texture);
        self.groups.clear();
    }

    /// Of one channel. Writes into the texture that is there when it has the same size.
    pub fn set_grey(
        &mut self,
        gpu: &Gpu,
        number: u32,
        size: (u32, u32),
        pixels: &[u8],
    ) -> Result<()> {
        let texel_count = size.0 as usize * size.1 as usize;
        if pixels.len() != texel_count {
            bail!(
                "UI texture {number} has {texel_count} pixels, not {}.",
                pixels.len()
            );
        }
        let format = wgpu::TextureFormat::R8Unorm;
        let has_place = |texture: &&UiTexture| texture.fits(size, format);
        if let Some(texture) = self.textures.get(&number).filter(has_place) {
            write_mip(gpu, texture.view.texture(), 0, pixels);
        } else {
            let texture = try_create_texture(gpu, "ui grey", size, format, &[pixels])?;
            self.set(number, &texture, false);
        }
        Ok(())
    }

    /// Without its smaller mips, as the UI shows images near their own size.
    pub fn set_image(&mut self, gpu: &Gpu, number: u32, image: &Texture) -> Result<()> {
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
        let name = &image.logical_path;
        let texture = try_create_texture(gpu, name, size, format, &[&mip.pixels])?;
        self.set(number, &texture, image.header.is_opaque != 0);
        Ok(())
    }

    /// Whether it hides what is under it.
    pub fn is_opaque(&self, number: u32) -> bool {
        let texture = self.textures.get(&number);
        texture.is_some_and(|texture| texture.is_opaque)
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
        let group = pipeline.bind(gpu, &reads)?;
        self.groups.insert(set, group.clone());
        Ok(Some(group))
    }
}
