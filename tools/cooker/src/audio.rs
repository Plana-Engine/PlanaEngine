//! Decodes WAV, FLAC, MP3 and OGG Vorbis, resamples to 48 kHz and encodes raw Opus packets.

use std::path::Path;

use maudio::audio::sample_rate::SampleRate;
use maudio::data_source::sources::decoder::{DecoderBuilder, DecoderOps};
use opus::{Application, Bitrate, Channels, Encoder, Signal};

use crate::files::{self, CookedFile};
use crate::format::{
    self, AUDIO_ENCODING_RAW_OPUS, AUDIO_PRE_ROLL_MS, AssetKind, AudioHeader, Chunk, Cooked,
    OPUS_FRAMES_PER_PACKET, chunk,
};
use plana_asset::manifest::check_asset_key;
use plana_asset::source_files::lower_extension;
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};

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

/// Whole samples of a decoded OGG file as a WAV file, so that one decoder converts every format.
fn decode_ogg_to_wav(encoded: &[u8]) -> Option<Vec<u8>> {
    const HEADER_BYTES: u32 = 36;
    const PCM: u16 = 1;
    const BITS_PER_SAMPLE: u16 = 16;
    let (channels, sample_rate, samples) = rustb_vorbis::decode_memory(encoded).ok()?;
    let channels = u16::try_from(channels).ok()?;
    let frame_bytes = channels.checked_mul(BITS_PER_SAMPLE / 8)?;
    let data_bytes = u32::try_from(samples.len()).ok()?.checked_mul(2)?;
    let mut wav = b"RIFF".to_vec();
    wav.extend(data_bytes.checked_add(HEADER_BYTES)?.to_le_bytes());
    wav.extend(b"WAVEfmt ");
    wav.extend(16_u32.to_le_bytes());
    wav.extend(PCM.to_le_bytes());
    wav.extend(channels.to_le_bytes());
    wav.extend(sample_rate.to_le_bytes());
    wav.extend(sample_rate.checked_mul(frame_bytes.into())?.to_le_bytes());
    wav.extend(frame_bytes.to_le_bytes());
    wav.extend(BITS_PER_SAMPLE.to_le_bytes());
    wav.extend(b"data");
    wav.extend(data_bytes.to_le_bytes());
    wav.extend(samples.iter().flat_map(|sample| sample.to_le_bytes()));
    Some(wav)
}

/// Decodes to 48 kHz; mono stays mono, everything else becomes stereo.
pub fn decode_audio(encoded: &[u8], lower_extension: &str) -> Result<DecodedAudio> {
    const BLOCK_FRAMES: usize = 4096;
    if encoded.is_empty() {
        bail!("audio file is empty");
    }
    let wav;
    let encoded = if lower_extension == ".ogg" {
        let Some(decoded) = decode_ogg_to_wav(encoded) else {
            bail!("corrupt or unsupported OGG Vorbis file");
        };
        wav = decoded;
        &wav
    } else {
        encoded
    };
    let source_format = DecoderBuilder::new_f32()
        .from_memory(encoded)
        .and_then(|decoder| decoder.data_format());
    let Ok(source_format) = source_format else {
        bail!("unsupported or corrupt audio file (expected WAV, FLAC, MP3 or OGG)");
    };
    let channels = target_channels(source_format.channels);
    let decoder = DecoderBuilder::new_f32()
        .channels(channels)
        .sample_rate(SampleRate::Sr48000)
        .from_memory(encoded);
    let Ok(mut decoder) = decoder else {
        bail!("audio decoder setup failed");
    };
    let mut samples = Vec::new();
    let mut block = vec![0.0; BLOCK_FRAMES * channels as usize];
    while let Ok(frames @ 1..) = decoder.read_pcm_frames_into(&mut block) {
        samples.extend_from_slice(&block[..frames * channels as usize]);
    }
    if samples.is_empty() {
        bail!("audio file decoded to no samples");
    }
    Ok(DecodedAudio { channels, samples })
}

fn opus_error(error: opus::Error) -> Error {
    Error::new(ErrorCode::Internal, error.to_string())
}

fn make_encoder(channels: u32, bitrate_kbps: u32) -> Result<Encoder> {
    let bits_per_sec = bitrate_kbps.saturating_mul(1000);
    let (layout, bits_per_sec) = match channels {
        1 => (Channels::Mono, bits_per_sec / 2),
        _ => (Channels::Stereo, bits_per_sec),
    };
    let mut encoder =
        Encoder::new(AUDIO_SAMPLE_RATE_HZ, layout, Application::Audio).map_err(opus_error)?;
    let bitrate = Bitrate::Bits(i32::try_from(bits_per_sec).unwrap_or(i32::MAX));
    encoder.set_bitrate(bitrate).map_err(opus_error)?;
    encoder.set_signal(Signal::Music).map_err(opus_error)?;
    encoder.set_complexity(10).map_err(opus_error)?;
    Ok(encoder)
}

/// Each packet is stored as its 16-bit length and its bytes; silence fills it past the end of the audio.
fn encode_packets(
    encoder: &mut Encoder,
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
        let size = encoder
            .encode_float(&packet_samples, &mut packet_bytes)
            .map_err(opus_error)?;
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
    let mut encoder = make_encoder(channels, bitrate_kbps)?;
    let pre_skip = encoder.get_lookahead().map_err(opus_error)?;
    let pre_skip = u32::try_from(pre_skip).unwrap_or(0);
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
        check_asset_key(key)?;
    }
    let source = read_file(input).context("cannot open audio source")?;
    let audio = decode_audio(&source, &lower_extension(input)).context(path_text(input))?;
    let cooked = cook_audio_data(&audio, format::content_hash(&source), bitrate_kbps)
        .context(path_text(input))?;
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
