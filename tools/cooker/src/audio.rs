//! Decodes WAV, FLAC, MP3 and OGG Vorbis, resamples to 48 kHz and encodes raw Opus packets.

use std::path::Path;

use crate::files::{self, CookedFile};
use crate::format::{
    self, AUDIO_ENCODING_RAW_OPUS, AUDIO_PRE_ROLL_MS, AUDIO_SAMPLE_RATE_HZ, AssetKind, AudioHeader,
    Chunk, Cooked, OPUS_FRAMES_PER_PACKET, chunk,
};
use crate::native::{self, AudioDecoder, OpusEncoder};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::uuid::Uuid;

/// The Opus target for stereo music in kilobits per second; mono uses half.
pub const DEFAULT_BITRATE_KBPS: u32 = 160;

pub struct DecodedAudio {
    pub channels: u32,
    pub samples: Vec<f32>,
}

pub struct CookedAudio {
    pub cooked: Cooked,
    pub total_frames: u64,
}

pub fn is_audio_extension(lower_extension: &str) -> bool {
    [".wav", ".flac", ".mp3", ".ogg"].contains(&lower_extension)
}

fn target_channels(source_channels: u32) -> u32 {
    if source_channels == 1 { 1 } else { 2 }
}

/// Decodes to 48 kHz; mono stays mono, everything else becomes stereo.
pub fn decode_audio(encoded: &[u8], lower_extension: &str) -> Result<DecodedAudio> {
    if encoded.is_empty() {
        bail!("audio file is empty");
    }
    if lower_extension == ".ogg" {
        let Some(pcm) = native::decode_ogg_vorbis(encoded) else {
            bail!("corrupt or unsupported OGG Vorbis file");
        };
        let channels = target_channels(pcm.channels);
        let Some(samples) = native::convert_pcm16(&pcm, channels, AUDIO_SAMPLE_RATE_HZ) else {
            bail!("audio conversion failed");
        };
        return Ok(DecodedAudio { channels, samples });
    }
    let Some(probe) = AudioDecoder::open(encoded, 0, 0) else {
        bail!("unsupported or corrupt audio file (expected WAV, FLAC, MP3 or OGG)");
    };
    let channels = target_channels(probe.channels());
    drop(probe);
    let Some(mut decoder) = AudioDecoder::open(encoded, channels, AUDIO_SAMPLE_RATE_HZ) else {
        bail!("audio decoder setup failed");
    };
    let samples = decoder.read_all();
    if samples.is_empty() {
        bail!("audio file decoded to no samples");
    }
    Ok(DecodedAudio { channels, samples })
}

/// Each packet is stored as its 16-bit length and its bytes; silence fills it past the end of the audio.
fn encode_packets(
    encoder: &mut OpusEncoder,
    audio: &DecodedAudio,
    packet_count: u32,
) -> Result<Vec<u8>> {
    let samples_per_packet = (OPUS_FRAMES_PER_PACKET * audio.channels) as usize;
    let mut packets = Vec::new();
    let mut packet_samples = vec![0.0; samples_per_packet];
    let mut packet_bytes = [0; 4000];
    let mut rest = audio.samples.as_slice();
    for _ in 0..packet_count {
        let (used, after) = rest.split_at(rest.len().min(samples_per_packet));
        rest = after;
        packet_samples[..used.len()].copy_from_slice(used);
        packet_samples[used.len()..].fill(0.0);
        let size = encoder.encode(&packet_samples, &mut packet_bytes)?;
        packets.extend((size as u16).to_le_bytes());
        packets.extend(&packet_bytes[..size]);
        if packets.len() > u32::MAX as usize {
            return Err(Error::new(
                ErrorCode::Unsupported,
                "encoded audio is too large",
            ));
        }
    }
    Ok(packets)
}

pub fn cook_audio_data(
    audio: &DecodedAudio,
    source_hash: Uuid,
    bitrate_kbps: u32,
) -> Result<CookedAudio> {
    let channels = audio.channels;
    if !(1..=2).contains(&channels)
        || audio.samples.is_empty()
        || !audio.samples.len().is_multiple_of(channels as usize)
    {
        bail!("audio must be 1 or 2 channel PCM (got {channels} channels)");
    }
    let mut encoder = OpusEncoder::new(
        AUDIO_SAMPLE_RATE_HZ,
        channels,
        bitrate_kbps * 1000 / if channels == 1 { 2 } else { 1 },
    )?;
    let pre_skip = encoder.lookahead();
    let total_frames = audio.samples.len() as u64 / u64::from(channels);
    let packet_count =
        (total_frames + u64::from(pre_skip)).div_ceil(u64::from(OPUS_FRAMES_PER_PACKET));
    let packet_count = u32::try_from(packet_count)
        .map_err(|_| Error::new(ErrorCode::Unsupported, "audio is too long"))?;
    let packets = encode_packets(&mut encoder, audio, packet_count)?;
    let header = AudioHeader {
        sample_rate_hz: AUDIO_SAMPLE_RATE_HZ,
        channel_count: channels as u16,
        encoding_kind: AUDIO_ENCODING_RAW_OPUS,
        reserved: 0,
        total_frames,
        pre_skip_samples: pre_skip,
        pre_roll_ms: AUDIO_PRE_ROLL_MS,
    };
    let chunks = [
        Chunk::new(chunk::AUDIO_HEADER, bytemuck::bytes_of(&header)),
        Chunk {
            id: chunk::AUDIO_PACKETS,
            param0: OPUS_FRAMES_PER_PACKET,
            param1: packet_count,
            payload: &packets,
        },
    ];
    let cooked = format::serialize_container(AssetKind::Audio, source_hash, &chunks)
        .context(".paudio container")?;
    Ok(CookedAudio {
        cooked,
        total_frames,
    })
}

pub struct AudioCookSummary {
    pub key: String,
    pub content_hash: Uuid,
    pub total_frames: u64,
    pub channels: u32,
    pub file: CookedFile,
}

pub fn cook_audio_file(
    input: &Path,
    output: &Path,
    key: &str,
    bitrate_kbps: u32,
    force: bool,
) -> Result<AudioCookSummary> {
    if !key.is_empty() {
        files::check_content_root(key)?;
    }
    let source = files::read_file(input).context("cannot open audio source")?;
    let audio =
        decode_audio(&source, &files::lower_extension(input)).context(files::path_text(input))?;
    let cooked = cook_audio_data(&audio, format::content_hash(&source), bitrate_kbps)
        .context(files::path_text(input))?;
    let key = if key.is_empty() {
        format!("engine://music/{}", files::file_name_text(input))
    } else {
        key.to_owned()
    };
    let file = files::write_cooked_asset(output, &key, AssetKind::Audio, &cooked.cooked, force)?;
    Ok(AudioCookSummary {
        key,
        content_hash: cooked.cooked.hash,
        total_frames: cooked.total_frames,
        channels: audio.channels,
        file,
    })
}
