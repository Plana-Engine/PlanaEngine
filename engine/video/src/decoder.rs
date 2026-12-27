use plana_core::bail;
use plana_core::error::{Result, ResultContext};

use crate::av1::{Av1Decoder, Av1Picture};
use crate::clip::VideoClip;

/// 8-bit pixels, BT.709 in the limited range. The planes of the colors have half the width and height.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct VideoPicture {
    pub width: u32,
    pub height: u32,
    pub brightness: Vec<u8>,
    pub chroma_blue: Vec<u8>,
    pub chroma_red: Vec<u8>,
}

/// Goes through a clip and holds its picture of the time.
pub struct VideoDecoder {
    clip: VideoClip,
    decoder: Av1Decoder,
    next_frame: usize,
    picture: Option<VideoPicture>,
}

impl VideoDecoder {
    pub fn new(clip: VideoClip) -> Result<Self> {
        Ok(Self {
            decoder: Av1Decoder::new(clip.header.width * clip.header.height)?,
            clip,
            next_frame: 0,
            picture: None,
        })
    }

    pub fn clip(&self) -> &VideoClip {
        &self.clip
    }

    pub fn picture(&self) -> Option<&VideoPicture> {
        self.picture.as_ref()
    }

    /// Goes on to the frame that is due at the time, and says whether that changed the picture.
    pub fn advance_to(&mut self, time_us: u64) -> Result<bool> {
        let frames = &self.clip.frames;
        let end = frames.partition_point(|frame| frame.time_us <= time_us);
        let mut shown = None;
        while self.next_frame < end {
            let index = self.next_frame;
            shown = self
                .decoder
                .decode(self.clip.frame_bytes(index))
                .context(format!("video frame {index}"))?;
            self.next_frame += 1;
        }
        let Some(shown) = shown else {
            return Ok(false);
        };
        self.keep(&shown)?;
        Ok(true)
    }

    fn keep(&mut self, shown: &Av1Picture) -> Result<()> {
        let (width, height) = shown.size();
        let expected = (self.clip.header.width, self.clip.header.height);
        if !shown.is_8_bit_420() || (width, height) != expected {
            bail!(
                "a video picture is not the clip's {}x{} 8-bit 4:2:0 ({width}x{height}, {} bits)",
                expected.0,
                expected.1,
                shown.bits()
            );
        }
        let picture = self.picture.get_or_insert_default();
        (picture.width, picture.height) = (width, height);
        shown.copy_plane(0, &mut picture.brightness);
        shown.copy_plane(1, &mut picture.chroma_blue);
        shown.copy_plane(2, &mut picture.chroma_red);
        Ok(())
    }

    /// The next time given may lie before the last one.
    pub fn restart(&mut self) {
        self.decoder.restart();
        self.next_frame = 0;
    }
}
