//! The images, videos and drawings that nodes show, and who has them.

use plana_core::hash::FastMap;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_draw::{NO_TEXTURE, UiVertex};
use plana_world::entity::EntityId;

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

/// The video that a node shows this frame.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct UiVideoPlay<'a> {
    pub node: EntityId,
    pub video: &'a str,
    pub r#loop: bool,
    pub finished_action: StringId,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UiVideoFrame {
    pub brightness_texture: u32,
    pub chroma_blue_texture: u32,
    pub chroma_red_texture: u32,
}

/// `None` while the image at a path is not loaded.
pub type UiImageResolver = Box<dyn FnMut(&str) -> Option<UiImage>>;
/// `None` while the video has no picture yet.
pub type UiVideoPlayer = Box<dyn FnMut(&UiVideoPlay) -> Option<UiVideoFrame>>;

#[derive(Default)]
pub(crate) struct Pictures {
    resolve_image: Option<UiImageResolver>,
    play_video: Option<UiVideoPlayer>,
    pub textures: FastMap<StringId, UiImage>,
    pub drawings: FastMap<StringId, UiDrawing>,
    images: FastMap<String, UiImage>,
    image_revision: u64,
}

crate::service!(Pictures, "UiPictures");

impl Pictures {
    pub fn new(resolve_image: Option<UiImageResolver>, play_video: Option<UiVideoPlayer>) -> Self {
        Self {
            resolve_image,
            play_video,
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
    pub fn image(&mut self, path: &str) -> Option<UiImage> {
        if let Some(known) = self.images.get(path) {
            return Some(*known);
        }
        let image = self.resolve_image.as_mut()?(path)?;
        if image.texture == NO_TEXTURE {
            return None;
        }
        self.images.insert(path.to_owned(), image);
        Some(image)
    }
    pub fn video_frame(&mut self, play: &UiVideoPlay) -> Option<UiVideoFrame> {
        self.play_video.as_mut()?(play)
    }
}
