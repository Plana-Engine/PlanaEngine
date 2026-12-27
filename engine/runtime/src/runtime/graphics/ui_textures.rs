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

/// The numbers of the textures with the letters of the game's UI and of the tools'.
pub const LETTERS: u32 = SCENE_PICTURE + 1;
pub const TOOL_LETTERS: u32 = LETTERS + 1;
const FIRST_IMAGE: u32 = TOOL_LETTERS + 1;

struct KnownImage {
    number: u32,
    content: Uuid,
}

/// The images that the UIs have asked for. They get their numbers at once, and the next frame drawn uploads them.
#[derive(Default)]
struct Images {
    by_path: FastMap<String, KnownImage>,
    waiting: Vec<(u32, std::sync::Arc<Texture>)>,
}

#[derive(Clone, Default)]
pub struct UiImages(Rc<RefCell<Images>>);

impl UiImages {
    /// An image of a UI, which is loaded for it.
    pub fn read(&self, assets: &AssetManager, path: &str) -> Option<UiImage> {
        let lease = assets.load_now::<Texture>(path);
        let image = lease.get()?;
        let size_pixels = Vec2::new(image.header.width as f32, image.header.height as f32);
        let mut images = self.0.borrow_mut();
        let next = FIRST_IMAGE + images.by_path.len() as u32;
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
    /// Of the letters on the graphics card, of the game and of the tools; 0 before the first upload.
    letters_revision: u64,
    tool_letters_revision: u64,
    /// How often a new graphics card had to get everything again.
    pub losses: u64,
}

impl UiTextures {
    /// Before the picture that shows them is drawn.
    pub fn upload(&mut self, renderer: &mut Renderer, ui: &UiWorld) -> Result<()> {
        self.upload_images(renderer);
        upload_letters(renderer, ui, LETTERS, &mut self.letters_revision)
    }
    pub fn upload_for_tools(&mut self, renderer: &mut Renderer, tools: &UiWorld) -> Result<()> {
        self.upload_images(renderer);
        let uploaded = &mut self.tool_letters_revision;
        upload_letters(renderer, tools, TOOL_LETTERS, uploaded)
    }

    fn upload_images(&self, renderer: &mut Renderer) {
        for (number, image) in self.images.0.borrow_mut().waiting.drain(..) {
            if let Err(problem) = renderer.set_ui_image(number, &image) {
                error!("UI image: {}", problem.message);
            }
        }
    }

    /// The UI asks for its images again when `losses` has changed.
    pub fn forget_uploads(&mut self) {
        *self.images.0.borrow_mut() = Images::default();
        self.letters_revision = 0;
        self.tool_letters_revision = 0;
        self.losses += 1;
    }
}

fn upload_letters(
    renderer: &mut Renderer,
    ui: &UiWorld,
    texture: u32,
    uploaded_revision: &mut u64,
) -> Result<()> {
    let letters = ui.glyph_atlas();
    if letters.revision != *uploaded_revision {
        let side = letters.size_pixels as u32;
        renderer.set_ui_grey(texture, (side, side), letters.levels)?;
        *uploaded_revision = letters.revision;
    }
    Ok(())
}
