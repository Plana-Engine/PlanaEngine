//! Decodes WAV, FLAC, MP3 and OGG Vorbis, resamples to 48 kHz and encodes raw Opus packets.

use std::io::{Cursor, ErrorKind};
use std::path::Path;

use opus::{Application, Bitrate, Channels, Encoder, Signal};
use rubato::audioadapter_buffers::direct::InterleavedSlice;
use rubato::{Fft, FixedSync, Resampler, WindowFunction};
use symphonia::core::audio::{Channels as Speakers, Position};
use symphonia::core::codecs::audio::AudioDecoderOptions;
use symphonia::core::errors::Error as DecodeError;
use symphonia::core::formats::probe::Hint;
use symphonia::core::formats::well_known::FORMAT_ID_WAVE;
use symphonia::core::formats::{FormatOptions, TrackType};
use symphonia::core::io::{MediaSourceStream, MediaSourceStreamOptions};
use symphonia::core::meta::MetadataOptions;

use crate::files::{self, CookedFile};
use crate::format::{
    self, AUDIO_ENCODING_RAW_OPUS, AUDIO_PRE_ROLL_MS, AssetKind, AudioHeader, Chunk, Cooked,
    OPUS_FRAMES_PER_PACKET, chunk,
};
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

struct SourceAudio {
    speakers: Speakers,
    sample_rate_hz: u32,
    /// One frame after the other.
    samples: Vec<f32>,
}

fn decode_error(error: &DecodeError) -> Error {
    Error::invalid(format!(
        "unsupported or damaged audio file (expected WAV, FLAC, MP3 or OGG Vorbis): {error}"
    ))
}

/// An MP3 says how long it is only in a header that encoders write into its first frame. Without one the length that
/// the reader gives is a guess from the size of the first frames.
fn has_mp3_length(encoded: &[u8]) -> bool {
    const TAG_HEADER_BYTES: usize = 10;
    const SEARCHED_BYTES: usize = 4096;
    let tag_bytes = match encoded.first_chunk::<TAG_HEADER_BYTES>() {
        Some([b'I', b'D', b'3', _, _, _, size @ ..]) => {
            let size = size
                .iter()
                .fold(0, |sum, &byte| sum << 7 | usize::from(byte & 0x7F));
            TAG_HEADER_BYTES + size
        }
        _ => 0,
    };
    let sound = encoded.get(tag_bytes..).unwrap_or_default();
    let start = &sound[..sound.len().min(SEARCHED_BYTES)];
    let headers = [b"Xing", b"Info", b"VBRI"];
    headers
        .iter()
        .any(|&header| memchr::memmem::find(start, header).is_some())
}

fn decode_whole_file(encoded: &[u8], lower_extension: &str) -> Result<SourceAudio> {
    let mut hint = Hint::new();
    hint.with_extension(lower_extension.trim_start_matches('.'));
    let stream = MediaSourceStream::new(
        Box::new(Cursor::new(encoded)),
        MediaSourceStreamOptions::default(),
    );
    let mut file = symphonia::default::get_probe()
        .probe(
            &hint,
            stream,
            FormatOptions::default(),
            MetadataOptions::default(),
        )
        .map_err(|error| decode_error(&error))?;
    let Some(track) = file.default_track(TrackType::Audio) else {
        bail!("the file has no sound");
    };
    let track_id = track.id;
    let is_guess = lower_extension == ".mp3" && !has_mp3_length(encoded);
    let expected_frames = track.num_frames.filter(|_| !is_guess);
    // A program that writes a WAV to a pipe cannot fill in its length: such a file ends where its bytes end.
    let was_piped = file.format_info().format == FORMAT_ID_WAVE && expected_frames.is_none();
    let Some(codec) = track.codec_params.as_ref().and_then(|codec| codec.audio()) else {
        bail!("the file does not say how its sound is encoded");
    };
    let mut decoder = symphonia::default::get_codecs()
        .make_audio_decoder(codec, &AudioDecoderOptions::default().verify(true))
        .map_err(|error| decode_error(&error))?;

    let mut format = None;
    let mut samples = Vec::new();
    let mut packet_samples = Vec::<f32>::new();
    loop {
        let packet = match file.next_packet() {
            Ok(Some(packet)) => packet,
            Ok(None) => break,
            Err(DecodeError::IoError(error))
                if was_piped && error.kind() == ErrorKind::UnexpectedEof =>
            {
                break;
            }
            Err(error) => return Err(decode_error(&error)),
        };
        if packet.track_id != track_id {
            continue;
        }
        let decoded = decoder
            .decode(&packet)
            .map_err(|error| decode_error(&error))?;
        if *format.get_or_insert_with(|| decoded.spec().clone()) != *decoded.spec() {
            bail!("the sample rate or the channels change within the file");
        }
        decoded.copy_to_vec_interleaved(&mut packet_samples);
        samples.extend_from_slice(&packet_samples);
    }
    let Some(format) = format.filter(|_| !samples.is_empty()) else {
        bail!("audio file decoded to no samples");
    };
    let frames = (samples.len() / format.channels().count()) as u64;
    if expected_frames.is_some_and(|expected| frames < expected) {
        bail!("the audio file is cut off after {frames} samples");
    }
    if decoder.finalize().verify_ok == Some(false) {
        bail!("the audio file is damaged: its checksum does not match");
    }
    Ok(SourceAudio {
        speakers: format.channels().clone(),
        sample_rate_hz: format.rate(),
        samples,
    })
}

/// How loud a speaker is in the left and the right channel, as ITU-R BS.775 mixes surround sound down.
fn stereo_part(speaker: Position) -> [f32; 2] {
    const FROM_THE_SIDE: f32 = std::f32::consts::FRAC_1_SQRT_2;
    match speaker {
        Position::FRONT_LEFT => [1.0, 0.0],
        Position::FRONT_RIGHT => [0.0, 1.0],
        Position::FRONT_CENTER | Position::REAR_CENTER => [FROM_THE_SIDE; 2],
        Position::REAR_LEFT | Position::SIDE_LEFT => [FROM_THE_SIDE, 0.0],
        Position::REAR_RIGHT | Position::SIDE_RIGHT => [0.0, FROM_THE_SIDE],
        _ => [0.0; 2],
    }
}

fn mix_to_stereo(speakers: &Speakers, samples: &[f32]) -> Result<Vec<f32>> {
    let Speakers::Positioned(positions) = speakers else {
        bail!(
            "the audio file does not say which speakers its {} channels are for; mix it to stereo",
            speakers.count()
        );
    };
    let parts: Vec<[f32; 2]> = positions.iter().map(stereo_part).collect();
    let loudest = parts
        .iter()
        .fold([0.0; 2], |sum, part| [sum[0] + part[0], sum[1] + part[1]]);
    let volume = 1.0 / loudest[0].max(loudest[1]).max(1.0);
    Ok(samples
        .chunks_exact(parts.len())
        .flat_map(|frame| {
            [0, 1].map(|side| {
                let mixed: f32 = frame
                    .iter()
                    .zip(&parts)
                    .map(|(sample, part)| sample * part[side])
                    .sum();
                mixed * volume
            })
        })
        .collect())
}

fn resample(samples: Vec<f32>, channels: usize, sample_rate_hz: u32) -> Result<Vec<f32>> {
    const LOWEST_RATE_HZ: u32 = 4_000;
    const HIGHEST_RATE_HZ: u32 = 768_000;
    const BLOCK_FRAMES: usize = 1024;
    if sample_rate_hz == AUDIO_SAMPLE_RATE_HZ {
        return Ok(samples);
    }
    if !(LOWEST_RATE_HZ..=HIGHEST_RATE_HZ).contains(&sample_rate_hz) {
        bail!("a sample rate of {sample_rate_hz} Hz is not supported");
    }
    let resample_error = |error: String| Error::new(ErrorCode::Internal, error);
    let mut resampler = Fft::new_custom(
        sample_rate_hz as usize,
        AUDIO_SAMPLE_RATE_HZ as usize,
        BLOCK_FRAMES,
        1,
        channels,
        WindowFunction::BlackmanHarris2,
        FixedSync::Both,
    )
    .map_err(|error| resample_error(error.to_string()))?;
    let frames = samples.len() / channels;
    let source = InterleavedSlice::new(&samples, channels, frames)
        .map_err(|error| resample_error(error.to_string()))?;
    let resampled = resampler
        .process_all(&source, frames, None)
        .map_err(|error| resample_error(error.to_string()))?;
    // The resampler rounds its own count with a fraction, which adds a sample to some whole seconds.
    let resampled_frames =
        (frames as u64 * u64::from(AUDIO_SAMPLE_RATE_HZ)).div_ceil(sample_rate_hz.into());
    let mut samples = resampled.take_data();
    samples.truncate(resampled_frames as usize * channels);
    Ok(samples)
}

/// Decodes to 48 kHz; mono stays mono, everything else becomes stereo.
pub fn decode_audio(encoded: &[u8], lower_extension: &str) -> Result<DecodedAudio> {
    if encoded.is_empty() {
        bail!("audio file is empty");
    }
    let source = decode_whole_file(encoded, lower_extension)?;
    let (channels, samples) = match source.speakers.count() {
        channels @ 1..=2 => (channels, source.samples),
        _ => (2, mix_to_stereo(&source.speakers, &source.samples)?),
    };
    Ok(DecodedAudio {
        channels: channels as u32,
        samples: resample(samples, channels, source.sample_rate_hz)?,
    })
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
        .ok()
        .ok_or_else(|| Error::new(ErrorCode::Unsupported, "audio is too long"))?;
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
    key: Option<&str>,
    bitrate_kbps: u32,
    force: bool,
) -> Result<AudioCookSummary> {
    let key = files::choose_key(key, "music", input)?;
    let source = read_file(input).context("cannot open audio source")?;
    let audio = decode_audio(&source, &lower_extension(input)).context(path_text(input))?;
    let cooked = cook_audio_data(&audio, format::content_hash(&source), bitrate_kbps)
        .context(path_text(input))?;
    let file = files::write_cooked_asset(output, &key, AssetKind::Audio, &cooked.cooked, force)?;
    Ok(AudioCookSummary {
        key,
        content_hash: cooked.cooked.hash,
        total_frames: cooked.total_frames,
        channels: audio.channels,
        file,
    })
}
