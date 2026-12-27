use plana_asset::format::{AssetKind, Container, VideoFrame, VideoHeader, chunk};
use plana_core::bail;
use plana_core::error::{Result, ResultContext};

const MAX_PICTURE_SIDE: u32 = 8192;

/// A cooked video: AV1 frames, and a sound as long as they are.
pub struct VideoClip {
    pub header: VideoHeader,
    pub frames: Vec<VideoFrame>,
    /// A cooked sound file.
    pub sound: Vec<u8>,
    data: Vec<u8>,
}

fn is_picture_side(pixels: u32) -> bool {
    pixels.is_multiple_of(2) && (1..=MAX_PICTURE_SIDE).contains(&pixels)
}

fn frame_bytes<'a>(data: &'a [u8], frame: &VideoFrame) -> Option<&'a [u8]> {
    let begin = usize::try_from(frame.offset_bytes).ok()?;
    let bytes = data.get(begin..begin.checked_add(frame.size_bytes as usize)?)?;
    (!bytes.is_empty()).then_some(bytes)
}

fn check_frames(frames: &[VideoFrame], data: &[u8]) -> Result<()> {
    if frames.is_empty() {
        bail!("it has no frames");
    }
    if let Some(index) = frames
        .iter()
        .position(|frame| frame_bytes(data, frame).is_none())
    {
        bail!("frame {index} is empty or runs past the frame data");
    }
    if !frames.is_sorted_by_key(|frame| frame.time_us) {
        bail!("the times of its frames go back");
    }
    Ok(())
}

impl VideoClip {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        Self::parse_container(bytes).context("cooked video")
    }

    fn parse_container(bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::Video])?;
        // Some damaged frames stop the whole program inside rav1d 1.1.0.
        if !container.is_undamaged() {
            bail!("the file is damaged; cook it again");
        }
        let header: VideoHeader = container.record(chunk::VIDEO_HEADER)?;
        if !is_picture_side(header.width) || !is_picture_side(header.height) {
            bail!("it needs an even picture size up to {MAX_PICTURE_SIDE}x{MAX_PICTURE_SIDE}");
        }
        let frames = container.optional_array(chunk::VIDEO_FRAMES)?;
        let data = container.chunk(chunk::VIDEO_DATA).unwrap_or_default();
        check_frames(&frames, data)?;
        let Some(sound) = container.chunk(chunk::VIDEO_SOUND) else {
            bail!("it has no sound");
        };
        Ok(Self {
            header,
            frames,
            sound: sound.to_vec(),
            data: data.to_vec(),
        })
    }

    /// The AV1 data of one frame.
    pub fn frame_bytes(&self, index: usize) -> &[u8] {
        let frame = self.frames.get(index);
        frame
            .and_then(|frame| frame_bytes(&self.data, frame))
            .unwrap_or_default()
    }
}
