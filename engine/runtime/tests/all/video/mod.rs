mod clip;
mod cooking;
mod decoder;

use plana_asset::format::{AssetKind, Chunk, Container, VideoHeader, chunk, serialize_container};
use plana_cooker::audio::DecodedAudio;
use plana_cooker::video::cook_video_data;
use plana_core::uuid::Uuid;
use plana_runtime::video::VideoClip;

/// 64x64 AV1: 4 red frames, then 4 blue frames, at 8 frames a second (BT.709, limited range). Made with
/// `ffmpeg -f lavfi -i "color=c=0xFF0000:s=64x64:r=8:d=0.5" -f lavfi -i "color=c=0x0000FF:s=64x64:r=8:d=0.5"`
/// `-filter_complex "[0:v][1:v]concat=n=2:v=1,scale=out_color_matrix=bt709:out_range=tv,format=yuv420p[v]"`
/// `-map "[v]" -c:v libsvtav1 -preset 8 -crf 30 -g 240 -f ivf two_colors.ivf`.
pub const TWO_COLORS: &[u8] = include_bytes!("two_colors.ivf");
const FRAME_US: u64 = 125_000;

const NO_SOUND: DecodedAudio = DecodedAudio {
    channels: 0,
    samples: Vec::new(),
};

fn cook(ivf: &[u8], sound: &DecodedAudio) -> Vec<u8> {
    let cooked = cook_video_data(ivf, sound, Uuid { high: 1, low: 2 }).unwrap();
    cooked.cooked.bytes
}

fn two_colors() -> VideoClip {
    VideoClip::parse(&cook(TWO_COLORS, &NO_SOUND)).unwrap()
}

/// The two colors in a file that gives another size.
fn cooked_with_size(width: u32, height: u32) -> Vec<u8> {
    let bytes = cook(TWO_COLORS, &NO_SOUND);
    let container = Container::parse(&bytes).unwrap();
    let header = VideoHeader {
        width,
        height,
        duration_us: 8 * FRAME_US,
    };
    let chunks: Vec<Chunk> = container
        .chunks
        .iter()
        .map(|entry| {
            let payload = match entry.chunk_id {
                chunk::VIDEO_HEADER => bytemuck::bytes_of(&header),
                _ => container.payload(entry).unwrap(),
            };
            Chunk::new(entry.chunk_id, payload)
        })
        .collect();
    let cooked = serialize_container(AssetKind::Video, Uuid::default(), &chunks);
    cooked.unwrap().bytes
}
