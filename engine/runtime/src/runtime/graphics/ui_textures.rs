//! Brings what the UI draws with to the graphics card: its letters and images.

use std::cell::RefCell;
use std::rc::Rc;

use log::error;
use plana_asset::asset_manager::AssetManager;
use plana_asset::texture::Texture;
use plana_core::error::Result;
use plana_core::hash::FastMap;
use plana_core::math::Vec2;
use plana_core::uuid::Uuid;
use plana_render::{Renderer, SCENE_PICTURE};
use plana_ui::{UiImage, UiWorld};

/// The number of the texture with the letters.
pub const LETTERS: u32 = SCENE_PICTURE + 1;

struct KnownImage {
    number: u32,
    content: Uuid,
}

/// The images that the UI has asked for. It gets their numbers at once, and the next frame drawn uploads them.
#[derive(Default)]
struct Images {
    by_path: FastMap<String, KnownImage>,
    waiting: Vec<(u32, std::sync::Arc<Texture>)>,
}

#[derive(Clone, Default)]
pub struct UiImages(Rc<RefCell<Images>>);

impl UiImages {
    pub fn read(&self, assets: &AssetManager, path: &str) -> Option<UiImage> {
        let lease = assets.load_now::<Texture>(path);
        let image = lease.get()?;
        let size_pixels = Vec2::new(image.header.width as f32, image.header.height as f32);
        let mut images = self.0.borrow_mut();
        let next = LETTERS + 1 + images.by_path.len() as u32;
        let known = images.by_path.entry(path.to_owned()).or_insert(KnownImage {
            number: next,
            content: Uuid::default(),
        });
        let texture = known.number;
        if known.content != image.content_hash {
            known.content = image.content_hash;
            images.waiting.push((texture, image.clone()));
        }
        Some(UiImage {
            texture,
            size_pixels,
        })
    }
}

#[derive(Default)]
pub struct UiTextures {
    pub images: UiImages,
    /// Of the letters on the graphics card; 0 before the first upload.
    letters_revision: u64,
    /// How often a new graphics card had to get everything again.
    pub losses: u64,
}

impl UiTextures {
    /// Before the picture that shows them is drawn.
    pub fn upload(&mut self, renderer: &mut Renderer, ui: &mut UiWorld) -> Result<()> {
        for (number, image) in self.images.0.borrow_mut().waiting.drain(..) {
            if let Err(problem) = renderer.set_ui_image(number, &image) {
                error!("UI image: {}", problem.message);
            }
        }
        let letters = ui.glyph_atlas();
        if letters.revision != self.letters_revision {
            let side = letters.size_pixels as u32;
            renderer.set_ui_grey(LETTERS, (side, side), letters.levels)?;
            self.letters_revision = letters.revision;
        }
        Ok(())
    }

    /// The UI asks for its images again when `losses` has changed.
    pub fn forget_uploads(&mut self) {
        *self.images.0.borrow_mut() = Images::default();
        self.letters_revision = 0;
        self.losses += 1;
    }
}
