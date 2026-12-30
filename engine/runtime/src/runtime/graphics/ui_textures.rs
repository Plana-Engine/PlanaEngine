//! Brings what the UI draws with to the graphics card: its letters, images and videos.

use std::cell::RefCell;
use std::rc::Rc;
use std::sync::Arc;

use log::error;
use plana_asset::asset_manager::AssetManager;
use plana_asset::texture::Texture;
use plana_core::asset_path::VECTOR_IMAGE_SUFFIX;
use plana_core::error::{ErrorCode, Result};
use plana_core::math::Vec2;
use plana_core::uuid::Uuid;
use plana_platform::file_system::FileSystem;
use plana_render::{Renderer, SCENE_PICTURE};
use plana_ui::{UiImage, UiImageResolver, UiImageScale, UiVideoFrame, UiWorld};
use plana_world::entity::EntityId;
use rustc_hash::FxHashMap;

use crate::runtime::ui_videos::ShownPicture;
use crate::vector_images::{VectorImage, VectorImageReader};

/// The numbers of the textures with the letters of the game's UI and of the tools'.
pub const LETTERS: u32 = SCENE_PICTURE + 1;
pub const TOOL_LETTERS: u32 = LETTERS + 1;

struct KnownImage {
    number: u32,
    content: Option<Uuid>,
}

struct DrawnSize {
    size_pixels: (u32, u32),
    number: u32,
    asked_in_update: u64,
}

struct KnownVectorImage {
    /// `None` when its file cannot be drawn.
    image: Option<VectorImage>,
    is_missing: bool,
    sizes: Vec<DrawnSize>,
}

#[derive(Default)]
struct VectorImages {
    reader: VectorImageReader,
    by_path: FxHashMap<String, KnownVectorImage>,
    newly_read: Vec<String>,
    /// Counts the updates of the game's UI.
    update: u64,
}

impl VectorImages {
    fn read(&mut self, files: &FileSystem, path: &str) {
        let read = self.reader.read(files, path);
        if let Err(problem) = &read {
            error!("UI image '{path}': {}", problem.message);
        }
        let is_missing = matches!(&read, Err(error) if error.code == ErrorCode::NotFound);
        if !is_missing {
            self.newly_read.push(path.to_owned());
        }
        let known = KnownVectorImage {
            image: read.ok(),
            is_missing,
            sizes: Vec::new(),
        };
        self.by_path.insert(path.to_owned(), known);
    }
}

fn size_in_pixels(image: &VectorImage, scale: UiImageScale) -> (u32, u32) {
    const LARGEST: f32 = 4096.0;
    let size = match scale {
        UiImageScale::FillsBox(size) => size,
        UiImageScale::PerPixel(factor) => image.size() * factor,
    };
    let size = size.round().clamp(Vec2::ONE, Vec2::splat(LARGEST));
    (size.x as u32, size.y as u32)
}

/// The images that the UIs have asked for. They get their numbers at once, and the next frame drawn uploads them.
#[derive(Default)]
struct Images {
    by_path: FxHashMap<String, KnownImage>,
    vector: VectorImages,
    waiting: Vec<(u32, Arc<Texture>)>,
    /// Numbers that no UI shows any more.
    unused: Vec<u32>,
    numbers: TextureNumbers,
}

/// Videos take some of them too.
#[derive(Default)]
struct TextureNumbers(u32);

impl TextureNumbers {
    fn take(&mut self) -> u32 {
        self.0 += 1;
        TOOL_LETTERS + self.0
    }
}

impl Images {
    fn vector_image(
        &mut self,
        files: &FileSystem,
        path: &str,
        scale: UiImageScale,
    ) -> Option<UiImage> {
        if !self.vector.by_path.contains_key(path) {
            self.vector.read(files, path);
        }
        let update = self.vector.update;
        let known = self.vector.by_path.get_mut(path)?;
        let image = known.image.as_ref()?;
        let size_pixels = size_in_pixels(image, scale);
        let shown = |texture| UiImage {
            texture,
            size_pixels: image.size(),
        };
        let mut sizes = known.sizes.iter_mut();
        if let Some(drawn) = sizes.find(|drawn| drawn.size_pixels == size_pixels) {
            drawn.asked_in_update = update;
            return Some(shown(drawn.number));
        }
        let texture = image.draw(path, size_pixels);
        let texture = texture
            .inspect_err(|problem| error!("UI image: {}", problem.message))
            .ok()?;
        let number = self.numbers.take();
        self.waiting.push((number, Arc::new(texture)));
        known.sizes.push(DrawnSize {
            size_pixels,
            number,
            asked_in_update: update,
        });
        Some(shown(number))
    }
}

#[derive(Clone, Default)]
pub struct UiImages(Rc<RefCell<Images>>);

impl UiImages {
    /// Loads the images of a UI, and draws those that are vector images.
    pub fn resolver(&self, files: Arc<FileSystem>, assets: Arc<AssetManager>) -> UiImageResolver {
        let images = self.clone();
        Box::new(move |path, scale| {
            if path.ends_with(VECTOR_IMAGE_SUFFIX) {
                return images.0.borrow_mut().vector_image(&files, path, scale);
            }
            let lease = assets.load_now::<Texture>(path);
            Some(images.show(path, lease.get()?))
        })
    }

    /// The sizes in pixels that a vector image is kept in.
    pub fn sizes_of(&self, path: &str) -> Vec<(u32, u32)> {
        let known = &self.0.borrow().vector.by_path;
        let sizes = known.get(path).into_iter().flat_map(|known| &known.sizes);
        sizes.map(|drawn| drawn.size_pixels).collect()
    }

    /// Drops the sizes that nothing has shown for a while, such as those of a window that was resized.
    pub(in crate::runtime) fn begin_update(&self) {
        const UPDATES_KEPT: u64 = 120;
        let mut images = self.0.borrow_mut();
        let Images { vector, unused, .. } = &mut *images;
        vector.update += 1;
        for known in vector.by_path.values_mut() {
            let gone = known.sizes.extract_if(.., |drawn| {
                drawn.asked_in_update + UPDATES_KEPT < vector.update
            });
            unused.extend(gone.map(|drawn| drawn.number));
        }
    }

    /// Of vector images. One that was missing is looked for again.
    pub(in crate::runtime) fn take_newly_read_paths(&self, files: &FileSystem) -> Vec<String> {
        let vector = &mut self.0.borrow_mut().vector;
        let missing = vector.by_path.iter().filter(|(_, known)| known.is_missing);
        let appeared = missing.filter(|(path, _)| files.exists(path));
        let appeared: Vec<_> = appeared.map(|(path, _)| path.clone()).collect();
        for path in appeared {
            vector.read(files, &path);
        }
        std::mem::take(&mut vector.newly_read)
    }

    /// `None` when no UI has shown it.
    pub(in crate::runtime) fn reload(
        &self,
        files: &FileSystem,
        path: &str,
        svg: &[u8],
    ) -> Option<Result<()>> {
        let mut images = self.0.borrow_mut();
        let Images { vector, unused, .. } = &mut *images;
        let known = vector.by_path.get_mut(path)?;
        let read = vector.reader.parse(files, svg);
        Some(read.map(|image| {
            known.image = Some(image);
            unused.extend(known.sizes.drain(..).map(|drawn| drawn.number));
        }))
    }

    /// An image that a tool holds itself. `name` gives the same texture each time, also with another image; ask again in
    /// every frame that shows it, since a new graphics card has none of the earlier ones.
    pub fn show(&self, name: &str, image: &Arc<Texture>) -> UiImage {
        let mut images = self.0.borrow_mut();
        let known = images.by_path.get(name);
        let texture = known.map(|known| known.number);
        let texture = texture.unwrap_or_else(|| images.numbers.take());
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
        let mut images = self.images.0.borrow_mut();
        for (number, image) in images.waiting.drain(..) {
            if let Err(problem) = renderer.set_ui_image(number, &image) {
                error!("UI image: {}", problem.message);
            }
        }
        for number in images.unused.drain(..) {
            renderer.remove_ui_texture(number);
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
                let numbers = &mut self.images.0.borrow_mut().numbers;
                UiVideoFrame {
                    brightness_texture: numbers.take(),
                    chroma_blue_texture: numbers.take(),
                    chroma_red_texture: numbers.take(),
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
