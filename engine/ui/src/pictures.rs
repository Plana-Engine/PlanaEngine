//! The images, videos and drawings that nodes show, and who has them.

use plana_core::asset_path::VECTOR_IMAGE_SUFFIX;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_draw::{NO_TEXTURE, UiVertex};
use plana_world::entity::EntityId;
use plana_world::world::Service;
use rustc_hash::FxHashMap;

use crate::UiKey;

/// An image on the GPU.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiImage {
    pub texture: u32,
    pub size_pixels: Vec2,
}

/// Triangles laid out in a box of `size_pixels`, which a `DrawingNode` stretches over itself.
#[derive(Clone, Debug, PartialEq)]
pub struct UiDrawing {
    pub size_pixels: Vec2,
    pub vertices: Vec<UiVertex>,
    pub indices: Vec<u32>,
}

/// The video that a node shows in the last frame.
#[derive(Clone, Debug, PartialEq)]
pub struct UiShownVideo {
    pub node: EntityId,
    pub video: String,
    pub r#loop: bool,
    pub finished_action: Option<StringId>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UiVideoFrame {
    pub brightness_texture: u32,
    pub chroma_blue_texture: u32,
    pub chroma_red_texture: u32,
}

/// How large an image is on the display, in pixels: an .svg is drawn for that size.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum UiImageScale {
    /// All of it fills a box of this size.
    FillsBox(Vec2),
    /// Each of its own pixels is this wide.
    PerPixel(f32),
}

/// `None` while the image at a path is not loaded. An .svg is asked for in every frame that shows it.
pub type UiImageResolver = Box<dyn FnMut(&str, UiImageScale) -> Option<UiImage>>;

#[derive(Default)]
pub(crate) struct Pictures {
    resolve_image: Option<UiImageResolver>,
    pub shown_videos: Vec<UiShownVideo>,
    pub video_frames: FxHashMap<EntityId, UiVideoFrame>,
    pub textures: FxHashMap<StringId, UiImage>,
    pub drawings: FxHashMap<StringId, UiDrawing>,
    images: FxHashMap<String, UiImage>,
    image_revision: u64,
}

impl Service for Pictures {
    const SERVICE_NAME: &'static str = "UiPictures";
    type Key = UiKey;
}

impl Pictures {
    pub fn new(resolve_image: Option<UiImageResolver>) -> Self {
        Self {
            resolve_image,
            ..Self::default()
        }
    }
    pub fn image_count(&self) -> usize {
        self.images.len()
    }
    /// Images are looked up again when the revision is another one.
    pub fn follow_image_revision(&mut self, revision: u64) {
        if self.image_revision != revision {
            self.image_revision = revision;
            self.images.clear();
        }
    }
    pub fn image(&mut self, path: &str, scale: UiImageScale) -> Option<UiImage> {
        if let Some(known) = self.images.get(path) {
            return Some(*known);
        }
        let image = self.resolve_image.as_mut()?(path, scale)?;
        if image.texture == NO_TEXTURE {
            return None;
        }
        if !path.ends_with(VECTOR_IMAGE_SUFFIX) {
            self.images.insert(path.to_owned(), image);
        }
        Some(image)
    }
    pub fn video_frame(&mut self, shown: UiShownVideo) -> Option<UiVideoFrame> {
        let frame = self.video_frames.get(&shown.node).copied();
        self.shown_videos.push(shown);
        frame
    }
}
