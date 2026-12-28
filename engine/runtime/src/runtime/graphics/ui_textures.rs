//! Brings what the UI draws with to the graphics card: its letters, images and videos.

use std::cell::RefCell;
use std::rc::Rc;
use std::sync::Arc;

use log::error;
use plana_asset::asset_manager::AssetManager;
use plana_asset::texture::Texture;
use plana_core::error::Result;
use plana_core::math::Vec2;
use plana_core::uuid::Uuid;
use plana_render::{Renderer, SCENE_PICTURE};
use plana_ui::{UiImage, UiVideoFrame, UiWorld};
use plana_world::entity::EntityId;
use rustc_hash::FxHashMap;

use crate::runtime::ui_videos::ShownPicture;

/// The numbers of the textures with the letters of the game's UI and of the tools'.
pub const LETTERS: u32 = SCENE_PICTURE + 1;
pub const TOOL_LETTERS: u32 = LETTERS + 1;

struct KnownImage {
    number: u32,
    content: Option<Uuid>,
}

/// The images that the UIs have asked for. They get their numbers at once, and the next frame drawn uploads them.
#[derive(Default)]
struct Images {
    by_path: FxHashMap<String, KnownImage>,
    waiting: Vec<(u32, Arc<Texture>)>,
    /// Videos take some of the numbers too.
    numbers_taken: u32,
}

impl Images {
    fn take_number(&mut self) -> u32 {
        self.numbers_taken += 1;
        TOOL_LETTERS + self.numbers_taken
    }
}

#[derive(Clone, Default)]
pub struct UiImages(Rc<RefCell<Images>>);

impl UiImages {
    /// An image of a UI, which is loaded for it.
    pub fn read(&self, assets: &AssetManager, path: &str) -> Option<UiImage> {
        let lease = assets.load_now::<Texture>(path);
        Some(self.show(path, lease.get()?))
    }

    /// An image that a tool holds itself. `name` gives the same texture each time, also with another image; ask again in
    /// every frame that shows it, since a new graphics card has none of the earlier ones.
    pub fn show(&self, name: &str, image: &Arc<Texture>) -> UiImage {
        let mut images = self.0.borrow_mut();
        let known = images.by_path.get(name);
        let texture = known.map(|known| known.number);
        let texture = texture.unwrap_or_else(|| images.take_number());
        let known = KnownImage {
            number: texture,
            content: image.content_hash,
        };
        let before = images.by_path.insert(name.to_owned(), known);
        if before.is_none_or(|before| before.content != image.content_hash) {
            images.waiting.push((texture, image.clone()));
        }
        UiImage {
            texture,
            size_pixels: Vec2::new(image.header.width as f32, image.header.height as f32),
        }
    }
}

/// The three planes of a video on the graphics card.
struct UploadedVideo {
    frame: UiVideoFrame,
    /// With the revision of its picture.
    video: (String, u64),
}

#[derive(Default)]
pub struct UiTextures {
    pub images: UiImages,
    videos: FxHashMap<EntityId, UploadedVideo>,
    /// Of the letters on the graphics card, of the game and of the tools; 0 before the first upload.
    letters_revision: u64,
    tool_letters_revision: u64,
    /// How often a new graphics card had to get everything again.
    pub losses: u64,
}

impl UiTextures {
    /// Before the picture that shows them is drawn.
    pub fn upload<'a>(
        &mut self,
        renderer: &mut Renderer,
        ui: &mut UiWorld,
        videos: impl Iterator<Item = ShownPicture<'a>>,
    ) -> Result<()> {
        self.upload_images(renderer);
        upload_letters(renderer, ui, LETTERS, &mut self.letters_revision)?;
        self.upload_videos(renderer, videos)?;
        ui.set_video_frames(self.videos.iter().map(|(node, video)| (*node, video.frame)));
        Ok(())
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

    fn upload_videos<'a>(
        &mut self,
        renderer: &mut Renderer,
        shown: impl Iterator<Item = ShownPicture<'a>>,
    ) -> Result<()> {
        let mut gone = std::mem::take(&mut self.videos);
        for shown in shown {
            let before = gone.remove(&shown.node);
            let is_there = before.as_ref().is_some_and(|before| {
                (before.video.0.as_str(), before.video.1) == (shown.video, shown.revision)
            });
            let frame = before.as_ref().map(|before| before.frame);
            let frame = frame.unwrap_or_else(|| {
                let mut numbers = self.images.0.borrow_mut();
                UiVideoFrame {
                    brightness_texture: numbers.take_number(),
                    chroma_blue_texture: numbers.take_number(),
                    chroma_red_texture: numbers.take_number(),
                }
            });
            if !is_there {
                let picture = shown.picture;
                let size = (picture.width, picture.height);
                let half = (size.0.div_ceil(2), size.1.div_ceil(2));
                renderer.set_ui_grey(frame.brightness_texture, size, &picture.brightness)?;
                renderer.set_ui_grey(frame.chroma_blue_texture, half, &picture.chroma_blue)?;
                renderer.set_ui_grey(frame.chroma_red_texture, half, &picture.chroma_red)?;
            }
            let video = (shown.video.to_owned(), shown.revision);
            self.videos
                .insert(shown.node, UploadedVideo { frame, video });
        }
        for video in gone.into_values() {
            renderer.remove_ui_texture(video.frame.brightness_texture);
            renderer.remove_ui_texture(video.frame.chroma_blue_texture);
            renderer.remove_ui_texture(video.frame.chroma_red_texture);
        }
        Ok(())
    }

    /// The UI asks for its images again when `losses` has changed.
    pub fn forget_uploads(&mut self) {
        *self.images.0.borrow_mut() = Images::default();
        self.videos.clear();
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
