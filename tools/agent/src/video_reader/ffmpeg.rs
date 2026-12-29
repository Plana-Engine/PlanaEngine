use std::ffi::OsStr;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_pictures::file::decode_png;
use plana_platform::process::find_executable_on_path;
use plana_render::Picture;

pub struct Video {
    ffmpeg: PathBuf,
    file: PathBuf,
    pub duration_sec: f64,
}

impl Video {
    pub fn open(file: &Path) -> Result<Self> {
        let programs = ["ffmpeg", "ffprobe"].map(find_executable_on_path);
        let [Some(ffmpeg), Some(ffprobe)] = programs else {
            let message = "reading a video needs ffmpeg, and it is not on PATH; install it";
            return Err(Error::new(ErrorCode::NotFound, message));
        };
        let mut probe = Command::new(ffprobe);
        probe
            .args(["-v", "error", "-select_streams", "v:0"])
            .args(["-show_entries", "stream=index:format=duration"])
            .args(["-of", "default=noprint_wrappers=1"])
            .arg(file);
        let told = run(probe)?;
        let told = String::from_utf8_lossy(&told);
        let find = |key: &str| told.lines().find_map(|line| line.strip_prefix(key));
        if find("index=").is_none() {
            return Err(Error::invalid("the file has no pictures"));
        }
        let duration_sec = find("duration=").and_then(|duration| duration.parse().ok());
        Ok(Self {
            ffmpeg,
            file: file.to_owned(),
            duration_sec: duration_sec
                .ok_or_else(|| Error::invalid("the file does not tell how long it is"))?,
        })
    }

    /// Made smaller where it is larger than `largest`; `None` after the last picture.
    pub fn read_still(&self, at_sec: f64, largest: (u32, u32)) -> Result<Option<Picture>> {
        let (width, height) = largest;
        let size = format!(
            "scale=w='min(iw,{width})':h='min(ih,{height})':force_original_aspect_ratio=decrease"
        );
        let mut read = Command::new(&self.ffmpeg);
        read.args(["-nostdin", "-v", "error", "-ss", &at_sec.to_string(), "-i"])
            .arg(&self.file)
            .args(["-map", "0:v:0", "-frames:v", "1", "-vf", &size])
            .args(["-c:v", "png", "-f", "image2pipe", "pipe:1"]);
        let png = run(read)?;
        (!png.is_empty()).then(|| decode_png(&png)).transpose()
    }
}

fn run(mut command: Command) -> Result<Vec<u8>> {
    let program = command.get_program().to_owned();
    let output = command.stdin(Stdio::null()).output();
    let output = output.map_err(|error| {
        let message = format!("{} did not start: {error}", name_of(&program));
        Error::new(ErrorCode::IoFailed, message)
    })?;
    if output.status.success() {
        return Ok(output.stdout);
    }
    let told = String::from_utf8_lossy(&output.stderr);
    let last = told.lines().last().unwrap_or("no message").to_owned();
    Err(Error::invalid(last)).context(name_of(&program))
}

fn name_of(program: &OsStr) -> String {
    let name = Path::new(program).file_name().unwrap_or(program);
    name.to_string_lossy().into_owned()
}
