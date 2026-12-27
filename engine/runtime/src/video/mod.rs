//! Reads cooked videos and decodes their pictures.

mod av1;
mod clip;
mod decoder;

pub use clip::VideoClip;
pub use decoder::{VideoDecoder, VideoPicture};
