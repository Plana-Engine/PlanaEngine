//! Runs `plana_cooker` beside the engine.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, Instant};

use plana_asset::far_mesh::FarMeshOrder;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::json::Json;
use plana_platform::disk::path_text;
use plana_platform::process::{ChildProcess, executable_folder};

const TIME_LIMIT: Duration = Duration::from_mins(10);

/// `None` in a package, which has no cooker beside its program.
pub fn find_cooker() -> Option<PathBuf> {
    let name = format!("plana_cooker{}", std::env::consts::EXE_SUFFIX);
    Some(executable_folder().join(name)).filter(|cooker| cooker.is_file())
}

/// One run of the cooker; dropping it stops the cooker.
pub struct CookProcess {
    process: ChildProcess,
    cooked: String,
    deadline: Instant,
}

impl CookProcess {
    /// Cooks `source` into `cooked_folder`, for assets whose keys start with `key`.
    pub fn start(cooker: &Path, source: &Path, cooked_folder: &Path, key: &str) -> Result<Self> {
        let mut command = Command::new(cooker);
        command.arg("--input").arg(source);
        command.arg("--output").arg(cooked_folder);
        command.args(["--prefix", key, "--json"]);
        Self::run(command, key.to_owned())
    }

    /// Cooks what changed in a content folder that an engine is using, whose keys start with `key_start`. Reports the keys of the sources:
    /// `{"cooked": [keys], "failed": {key: error}, "deleted": [keys]}`.
    pub fn start_changed(cooker: &Path, content: &Path, key_start: &str) -> Result<Self> {
        let mut command = Command::new(cooker);
        command.arg("--content").arg(content);
        command.args(["--prefix", key_start, "--while-running", "--json"]);
        Self::run(command, path_text(content))
    }

    /// Makes the merged meshes of a level.
    pub fn start_far_meshes(
        cooker: &Path,
        order: FarMeshOrder,
        cooked_folder: &Path,
    ) -> Result<Self> {
        let mut command = Command::new(cooker);
        command
            .arg("--far-meshes")
            .arg("--output")
            .arg(cooked_folder);
        let cooked = order.key_start.clone();
        // It can be long.
        Self::run_with_input(command, cooked, move || order.to_json().to_compact_text())
    }

    /// Reports the image files an .fbx needs beside it: `{"found": [paths], "missing": [names]}`.
    pub fn list_fbx_textures(cooker: &Path, fbx: &Path) -> Result<Self> {
        let mut command = Command::new(cooker);
        command.arg("--input").arg(fbx).arg("--list-textures");
        Self::run(command, path_text(fbx))
    }

    /// Reports stills spread evenly over a part of a video, `to_sec` being its end where there is none:
    /// `{"duration_sec": number, "stills": [{"at_sec": number, "png_base64": text}]}`.
    pub fn list_stills(
        cooker: &Path,
        video: &Path,
        count: u32,
        (from_sec, to_sec): (f64, Option<f64>),
        largest: (u32, u32),
    ) -> Result<Self> {
        let mut command = Command::new(cooker);
        command.arg("--input").arg(video);
        command.args(["--list-stills", &count.to_string()]);
        command.args(["--from-sec", &from_sec.to_string()]);
        if let Some(to_sec) = to_sec {
            command.args(["--to-sec", &to_sec.to_string()]);
        }
        let (width, height) = (largest.0.to_string(), largest.1.to_string());
        command.args(["--largest-still", &width, &height]);
        Self::run(command, path_text(video))
    }

    fn run(command: Command, cooked: String) -> Result<Self> {
        Self::run_with_input(command, cooked, String::new)
    }
    fn run_with_input(
        command: Command,
        cooked: String,
        input: impl FnOnce() -> String + Send + 'static,
    ) -> Result<Self> {
        let mut process = ChildProcess::start(command).context("plana_cooker did not start")?;
        process.write_last(input);
        Ok(Self {
            process,
            cooked,
            deadline: Instant::now() + TIME_LIMIT,
        })
    }

    /// The cooker's report, once it ended. Logs the warnings in it.
    pub fn take_report(&mut self) -> Option<Result<Json>> {
        let Some(exit_code) = self.process.exit_code() else {
            let is_over_time = Instant::now() > self.deadline;
            return is_over_time.then(|| {
                let message = "plana_cooker took over 10 minutes and was stopped";
                Err(Error::new(ErrorCode::IoFailed, message))
            });
        };
        Some(self.read_report(exit_code))
    }

    fn read_report(&mut self, exit_code: i32) -> Result<Json> {
        if exit_code != 0 {
            let errors = self.process.take_error_lines();
            let error = errors.last().map_or("no error output", String::as_str);
            let message = format!("plana_cooker failed (exit code {exit_code}): {error}");
            return Err(Error::invalid(message));
        }
        let text = self.process.take_output_lines().join("\n");
        let report = Json::parse(text.as_bytes()).context("plana_cooker's report is not JSON")?;
        for warning in report["warnings"].elements() {
            let warning = warning.as_str().unwrap_or_default();
            log::warn!("Cooking '{}': {warning}", self.cooked);
        }
        Ok(report)
    }
}
