//! Pictures and films of the 3D Viewport, without the Editor around it.

use log::{error, info};
use plana_agent::recorder::RecordingOptions;
use plana_agent::screenshot::save_screenshot;
use plana_core::json::Json;
use plana_core::names::file_name;
use plana_platform::disk::{local_time_stamp_for_file_name, path_text};
use plana_platform::process::find_executable_on_path;

use crate::context::EditorContext;

const MOST_RECORDED_SEC: u32 = 30;

/// "campfire" of "engine://particles/campfire.particle.json".
fn name_recording(scene: Option<&str>) -> &str {
    let name = scene.and_then(|path| file_name(path).split('.').next());
    name.filter(|name| !name.is_empty()).unwrap_or("scene")
}

impl EditorContext<'_> {
    pub(crate) fn capture_viewport(&mut self) {
        match save_screenshot(self.runtime_mut()) {
            Ok(saved) => {
                let key = if saved.copied_to_clipboard.is_ok() {
                    "editor.status.captured_and_copied"
                } else {
                    "editor.status.captured"
                };
                let file = path_text(&saved.file);
                info!("Captured {}x{}: {file}", saved.width, saved.height);
                let values = [
                    ("width", saved.width.into()),
                    ("height", saved.height.into()),
                    ("file", file.into()),
                ];
                self.say_with(key, values);
            }
            Err(failure) => {
                error!("Capture failed: {}", failure.message);
                self.tell_failure("editor.status.capture_failed", failure.message);
            }
        }
    }
    fn tell_failure(&mut self, key: &str, reason: String) {
        let text = self.text_with(key, [("reason", reason.into())]);
        self.show_error(text);
    }

    pub(crate) fn toggle_recording(&mut self) {
        if self.commands.is_filming() {
            self.commands.finish_recording();
            self.say("editor.status.saving_recording");
            return;
        }
        let defaults = RecordingOptions::default();
        let options = RecordingOptions {
            frame_count: MOST_RECORDED_SEC * defaults.frames_per_sec,
            still_count: MOST_RECORDED_SEC,
            plays_simulation: false,
            ..defaults
        };
        self.start_recording(options);
    }
    /// The effect that is open by itself, from its start.
    pub(crate) fn record_effect(&mut self, length_sec: u32) {
        let defaults = RecordingOptions::default();
        self.start_recording(RecordingOptions {
            frame_count: length_sec * defaults.frames_per_sec,
            ..defaults
        });
    }
    fn start_recording(&mut self, options: RecordingOptions) {
        // Every recording has a name of its own, so that an earlier one stays to compare with.
        let has_video = find_executable_on_path("ffmpeg").is_some();
        let path = format!(
            "capture/{}_{}.{}",
            name_recording(self.runtime().scene_path()),
            local_time_stamp_for_file_name(),
            if has_video { "mp4" } else { "png" }
        );
        match self.commands.start_recording(&path, options) {
            Ok(()) if has_video => self.show_status(""),
            Ok(()) => self.say("editor.status.recording_pictures"),
            Err(failure) => self.tell_failure("editor.status.recording_failed", failure.message),
        }
    }

    /// In every frame.
    pub(crate) fn report_ended_recording(&mut self) {
        match self.commands.take_ended_recording() {
            Some(Ok(report)) => {
                let file = report.str_or("video_path", report.str_or("sheet_path", ""));
                self.say_with("editor.status.recorded", [("file", file.into())]);
            }
            Some(Err(failure)) => {
                self.tell_failure("editor.status.recording_failed", failure.message);
            }
            None => {}
        }
    }

    pub(crate) fn describe_recording(&self) -> Option<String> {
        let values: [(&str, Json); 2] = [
            (
                "seconds",
                format!("{:.0}", self.commands.recorded_sec()).into(),
            ),
            ("limit", MOST_RECORDED_SEC.into()),
        ];
        let is_filming = self.commands.is_filming();
        is_filming.then(|| self.text_with("editor.status.recording", values))
    }
}
