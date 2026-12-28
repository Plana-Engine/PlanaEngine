//! ffmpeg (found on PATH at cook time; it is never linked or shipped) turns a video into AV1 frames in an IVF file and
//! its first sound track into 48 kHz WAV; `cook_video_data` packs the frames and the sound into one container.

use std::ops::Range;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use bytemuck::{Pod, Zeroable};

use crate::audio::{DEFAULT_BITRATE_KBPS, DecodedAudio, cook_audio_data, decode_audio};
use crate::files::{self, CookedFile};
use crate::format::{
    self, AUDIO_SAMPLE_RATE_HZ, AssetKind, Chunk, Cooked, VideoFrame, VideoHeader, chunk,
};
use plana_core::bail;
use plana_core::bytes::read_pod;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};

const IVF_FRAME_HEADER_BYTES: usize = 12;
const MICROSECONDS_PER_SECOND: u64 = 1_000_000;
const SINGLE_FRAME_MICROSECONDS: u64 = MICROSECONDS_PER_SECOND / 30;
/// The sound is as long as the video, so a wrong time in the file would ask for any amount of memory.
const MOST_HOURS: u64 = 2;

#[derive(Clone, Copy, Default, Pod, Zeroable)]
#[repr(C)]
struct IvfHeader {
    signature: [u8; 4],
    version: u16,
    header_bytes: u16,
    four_cc: [u8; 4],
    width: u16,
    height: u16,
    timebase_denominator: u32,
    timebase_numerator: u32,
    frame_count: u32,
    unused: u32,
}
const _: () = assert!(size_of::<IvfHeader>() == 32);

struct IvfFrame {
    bytes: Range<usize>,
    pts: u64,
}

fn read_ivf(bytes: &[u8]) -> Result<(IvfHeader, Vec<IvfFrame>)> {
    let header: IvfHeader = read_pod(bytes, 0).unwrap_or_default();
    if &header.signature != b"DKIF"
        || usize::from(header.header_bytes) < size_of::<IvfHeader>()
        || header.timebase_denominator == 0
        || header.timebase_numerator == 0
    {
        bail!("not an IVF file");
    }
    if &header.four_cc != b"AV01" {
        let message = format!(
            "IVF holds {}, not AV1",
            String::from_utf8_lossy(&header.four_cc)
        );
        return Err(Error::new(ErrorCode::Unsupported, message));
    }
    let mut frames = Vec::new();
    let mut offset = usize::from(header.header_bytes);
    while offset < bytes.len() {
        let size: Option<u32> = read_pod(bytes, offset);
        let pts: Option<u64> = read_pod(bytes, offset + 4);
        let begin = offset + IVF_FRAME_HEADER_BYTES;
        let (Some(size), Some(pts)) = (size, pts) else {
            bail!("IVF frame {} is cut short", frames.len());
        };
        if size == 0 || size as usize > bytes.len() - begin {
            bail!("IVF frame {} is cut short", frames.len());
        }
        offset = begin + size as usize;
        frames.push(IvfFrame {
            bytes: begin..offset,
            pts,
        });
    }
    if frames.is_empty() {
        bail!("IVF file has no frames");
    }
    Ok((header, frames))
}

struct FinishedProcess {
    succeeded: bool,
    error_lines: Vec<String>,
}

fn run_ffmpeg(ffmpeg: &Path, arguments: &[&str]) -> Result<FinishedProcess> {
    let output = Command::new(ffmpeg)
        .args(arguments)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .output();
    let output = output.map_err(|error| {
        Error::new(
            ErrorCode::IoFailed,
            format!("ffmpeg did not start: {error}"),
        )
    })?;
    let error_lines = String::from_utf8_lossy(&output.stderr)
        .lines()
        .map(str::to_owned)
        .collect();
    Ok(FinishedProcess {
        succeeded: output.status.success(),
        error_lines,
    })
}

fn last_lines(lines: &[String]) -> String {
    let last = &lines[lines.len().saturating_sub(4)..];
    if last.is_empty() {
        "no message".to_owned()
    } else {
        last.join(" / ")
    }
}

// AV1 encoders in the order tried: SVT-AV1 is fast, libaom is in every ffmpeg build that has AV1 at all.
const ENCODER_ARGUMENTS: [&[&str]; 2] = [
    &["-c:v", "libsvtav1", "-preset", "8", "-crf", "30"],
    &[
        "-c:v",
        "libaom-av1",
        "-cpu-used",
        "6",
        "-row-mt",
        "1",
        "-crf",
        "30",
        "-b:v",
        "0",
    ],
];
const PICTURE_ARGUMENTS: [&str; 14] = [
    "-g",
    "240",
    "-vf",
    "scale=trunc(iw/2)*2:trunc(ih/2)*2:out_color_matrix=bt709:out_range=tv,format=yuv420p",
    "-colorspace",
    "bt709",
    "-color_primaries",
    "bt709",
    "-color_trc",
    "bt709",
    "-color_range",
    "tv",
    "-f",
    "ivf",
];

fn encode_av1(ffmpeg: &Path, input: &str, ivf: &str) -> Result<()> {
    let mut failures = String::new();
    for encoder in ENCODER_ARGUMENTS {
        let begin = [
            "-nostdin", "-v", "error", "-y", "-i", input, "-map", "0:v:0", "-an",
        ];
        let run = run_ffmpeg(
            ffmpeg,
            &[&begin, encoder, &PICTURE_ARGUMENTS, &[ivf]].concat(),
        )?;
        if run.succeeded {
            return Ok(());
        }
        failures += &format!("{} ({}); ", encoder[1], last_lines(&run.error_lines));
    }
    Err(Error::new(
        ErrorCode::Unsupported,
        format!("ffmpeg could not encode AV1: {failures}"),
    ))
}

/// The first sound track as 48 kHz stereo; no sound track gives no channels (silence).
fn extract_sound(ffmpeg: &Path, input: &str, wav: &Path) -> Result<DecodedAudio> {
    let (rate, output) = (AUDIO_SAMPLE_RATE_HZ.to_string(), path_text(wav));
    #[rustfmt::skip]
    let arguments = [
        "-nostdin", "-v", "error", "-y", "-i", input, "-map", "0:a:0?", "-vn", "-ac", "2", "-ar", &rate,
        // A WAV has no start time: silence fills the time before a sound that starts later than the file.
        "-af", "aresample=async=1:first_pts=0", "-c:a", "pcm_s16le", "-f", "wav", &output,
    ];
    let run = run_ffmpeg(ffmpeg, &arguments)?;
    if !run.succeeded {
        if run
            .error_lines
            .iter()
            .any(|line| line.contains("does not contain any stream"))
        {
            return Ok(DecodedAudio {
                channels: 0,
                samples: Vec::new(),
            });
        }
        bail!(
            "ffmpeg could not read the sound: {}",
            last_lines(&run.error_lines)
        );
    }
    decode_audio(&read_file(wav)?, ".wav")
}

pub fn is_video_extension(lower_extension: &str) -> bool {
    [".mp4", ".mov", ".webm", ".mkv"].contains(&lower_extension)
}

pub struct CookedVideo {
    pub cooked: Cooked,
    pub header: VideoHeader,
    pub frame_count: u32,
}

/// `ivf` holds AV1 as `ffmpeg -c:v libsvtav1 -f ivf` writes it. Sound with no channels is silence.
pub fn cook_video_data(ivf: &[u8], sound: &DecodedAudio, source_hash: Uuid) -> Result<CookedVideo> {
    let (ivf_header, ivf_frames) = read_ivf(ivf)?;
    let (width, height) = (u32::from(ivf_header.width), u32::from(ivf_header.height));
    if width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0 {
        bail!("video is {width}x{height}; width and height must be even");
    }
    let to_microseconds = |pts: u64| {
        let ticks = u128::from(pts) * u128::from(ivf_header.timebase_numerator);
        let time_us = ticks * u128::from(MICROSECONDS_PER_SECOND)
            / u128::from(ivf_header.timebase_denominator);
        u64::try_from(time_us)
            .ok()
            .filter(|&time_us| time_us <= MOST_HOURS * 60 * 60 * MICROSECONDS_PER_SECOND)
            .ok_or_else(|| Error::invalid(format!("the video is longer than {MOST_HOURS} hours")))
    };
    if !ivf_frames.is_sorted_by_key(|frame| frame.pts) {
        bail!("IVF frames are not in presentation order");
    }
    let first_pts = ivf_frames[0].pts;
    let mut frames: Vec<VideoFrame> = Vec::with_capacity(ivf_frames.len());
    let mut data = Vec::new();
    for frame in ivf_frames {
        frames.push(VideoFrame {
            offset_bytes: data.len() as u64,
            time_us: to_microseconds(frame.pts - first_pts)?,
            size_bytes: frame.bytes.len() as u32,
            reserved: 0,
        });
        data.extend_from_slice(&ivf[frame.bytes]);
    }
    let (last_us, last_frame_us) = match frames.as_slice() {
        [.., before, last] => (last.time_us, last.time_us - before.time_us),
        [last] => (last.time_us, SINGLE_FRAME_MICROSECONDS),
        [] => (0, SINGLE_FRAME_MICROSECONDS),
    };
    let header = VideoHeader {
        width,
        height,
        duration_us: last_us + last_frame_us.max(1),
    };

    let channels = if sound.channels == 0 {
        2
    } else {
        sound.channels
    };
    let sound_frames =
        header.duration_us * u64::from(AUDIO_SAMPLE_RATE_HZ) / MICROSECONDS_PER_SECOND;
    let mut fitted = DecodedAudio {
        channels,
        samples: sound.samples.clone(),
    };
    fitted
        .samples
        .resize((sound_frames * u64::from(channels)) as usize, 0.0);
    let cooked_sound =
        cook_audio_data(&fitted, source_hash, DEFAULT_BITRATE_KBPS).context("video sound")?;

    let frame_count = frames.len() as u32;
    let chunks = [
        Chunk::new(chunk::VIDEO_HEADER, bytemuck::bytes_of(&header)),
        Chunk {
            param0: frame_count,
            ..Chunk::new(chunk::VIDEO_FRAMES, bytemuck::cast_slice(&frames))
        },
        Chunk::new(chunk::VIDEO_DATA, &data),
        Chunk::new(chunk::VIDEO_SOUND, &cooked_sound.cooked.bytes),
    ];
    let cooked = format::serialize_container(AssetKind::Video, source_hash, &chunks)
        .context("video container")?;
    Ok(CookedVideo {
        cooked,
        header,
        frame_count,
    })
}

/// Removed with everything in it when dropped.
struct ScratchFolder(PathBuf);
impl ScratchFolder {
    /// One folder per cook: two cooks of the same source (parallel builds or tests) must not share ffmpeg's files.
    fn new() -> Result<Self> {
        let folder = std::env::temp_dir().join(format!("plana_video_{}", Uuid::new_random()));
        std::fs::create_dir_all(&folder).map_err(|error| {
            Error::new(
                ErrorCode::IoFailed,
                format!(
                    "cannot make the scratch folder {}: {error}",
                    path_text(&folder)
                ),
            )
        })?;
        Ok(Self(folder))
    }
}
impl Drop for ScratchFolder {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

fn find_ffmpeg() -> Option<PathBuf> {
    let name = format!("ffmpeg{}", std::env::consts::EXE_SUFFIX);
    std::env::split_paths(&std::env::var_os("PATH")?)
        .filter(|folder| !folder.as_os_str().is_empty())
        .map(|folder| folder.join(&name))
        .find(|file| file.is_file())
}

fn convert_and_cook(input: &Path, source_hash: Uuid) -> Result<CookedVideo> {
    let Some(ffmpeg) = find_ffmpeg() else {
        return Err(Error::new(
            ErrorCode::NotFound,
            "cooking a video needs ffmpeg on PATH (Windows: `winget install ffmpeg`, then open a new terminal; Linux: \
             `apt install ffmpeg`); the game itself does not",
        ));
    };
    let scratch = ScratchFolder::new()?;
    let ivf = scratch.0.join("video.ivf");
    let convert = || {
        encode_av1(&ffmpeg, &path_text(input), &path_text(&ivf))?;
        let sound = extract_sound(&ffmpeg, &path_text(input), &scratch.0.join("sound.wav"))?;
        cook_video_data(&read_file(&ivf)?, &sound, source_hash)
    };
    convert().context(path_text(input))
}

pub struct FreshVideo {
    pub header: VideoHeader,
    pub frame_count: u32,
}

pub struct VideoCookSummary {
    pub key: String,
    pub cooked_path: String,
    pub manifest_path: String,
    /// Nothing when the video was already cooked from this source.
    pub fresh: Option<FreshVideo>,
}

pub fn cook_video_file(
    input: &Path,
    output: &Path,
    key: Option<&str>,
    force: bool,
) -> Result<VideoCookSummary> {
    let key = files::choose_key(key, "videos", input)?;
    let source_hash = format::content_hash(&read_file(input)?);
    if !force
        && let Some(cooked_path) =
            files::find_cooked_path_made_from(output, &key, AssetKind::Video, source_hash)
    {
        let manifest_path = path_text(&files::manifest_path_in(output));
        return Ok(VideoCookSummary {
            key,
            cooked_path,
            manifest_path,
            fresh: None,
        });
    }
    let CookedVideo {
        cooked,
        header,
        frame_count,
    } = convert_and_cook(input, source_hash)?;
    let CookedFile {
        cooked_path,
        manifest_path,
        ..
    } = files::write_cooked_asset(output, &key, AssetKind::Video, &cooked, force)?;
    Ok(VideoCookSummary {
        key,
        cooked_path,
        manifest_path,
        fresh: Some(FreshVideo {
            header,
            frame_count,
        }),
    })
}
