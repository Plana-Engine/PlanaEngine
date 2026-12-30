//! Pictures of the world for tools: one at a time, or every frame of a recording.

use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use plana_core::error::{Error, ErrorCode, Result};
use plana_render::camera::Camera as RenderCamera;
use plana_render::scene::RenderScene;
use plana_render::{Picture, Room};
use plana_render_extract::{HistoryUse, RenderExtractor, ViewerCamera};
use plana_rhi::renderdoc;
use plana_world::components::{Projection, ProjectionKind, Transform};
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, FrameTime, TimePause};
use plana_world::world_systems::ActiveCamera;

use super::super::Runtime;

pub(super) fn no_renderer() -> Error {
    let message = "the engine draws nothing on this machine or was started without (start with --render or --window)";
    Error::new(ErrorCode::Unsupported, message)
}

/// Gets the picture of every recorded frame. An error stops the recording.
pub type PictureSink = Box<dyn FnMut(Picture) -> Result<()>>;

/// Draws frames of the same length, so that a film of them runs evenly.
pub struct FrameRecording {
    pub frame_sec: f64,
    /// Films from here instead of from the camera of the game.
    pub view: Option<Transform>,
    pub sink: PictureSink,
}

pub struct RenderdocCapture {
    pub file: PathBuf,
    /// RenderDoc takes ray tracing away from cards whose driver cannot repeat it in a capture.
    pub traces_rays: bool,
}

pub(in super::super) struct RunningRecording {
    pub frame_sec: f64,
    next_frame: Instant,
    sink: PictureSink,
    /// The camera of the tools before the recording took it.
    replaced_camera: Option<ViewerCamera>,
}

impl RunningRecording {
    /// A person who watches sees the film in real time.
    pub fn wait_for_next_frame(&mut self) {
        std::thread::sleep(self.next_frame.saturating_duration_since(Instant::now()));
        let next = self.next_frame + Duration::from_secs_f64(self.frame_sec);
        self.next_frame = next.max(Instant::now());
    }
}

impl Runtime {
    /// The one its picture was drawn from, or else the one of the game.
    pub(in super::super) fn camera_of_last_picture(&self) -> Option<RenderCamera> {
        let graphics = self.graphics.as_ref();
        let drawn = graphics.and_then(|graphics| graphics.last_camera);
        drawn.or_else(|| self.drawn_camera())
    }

    /// The world as it is now, with the UI, drawn as the next frame of the game. Assets that are still loading are left
    /// out unless it waits for them.
    pub fn draw_picture(&mut self, wait_for_assets: bool) -> Result<Picture> {
        self.prepare_capture(wait_for_assets)?;
        let mut scene = self.extract_now(wait_for_assets, HistoryUse::Read)?;
        scene.post_process.force_instant_exposure |= wait_for_assets;
        self.update_ui(0.0);
        self.draw_alone(scene)?;
        self.read_picture()
    }

    /// The same picture as a capture that RenderDoc opens. `file` has no ending.
    pub fn capture_for_renderdoc(&mut self, file: &Path) -> Result<RenderdocCapture> {
        self.require_graphics()?;
        self.finish_picture()?;
        let file = renderdoc::capture(file, || self.draw_picture(false).map(drop))?;
        let graphics = self.graphics.as_ref().ok_or_else(no_renderer)?;
        Ok(RenderdocCapture {
            file,
            traces_rays: graphics.thread.renderer().traces_rays(),
        })
    }

    /// Depends on the world alone, not on the frames before: everything is loaded, and what builds up over several
    /// frames has come to rest.
    pub fn draw_settled_picture(&mut self) -> Result<Picture> {
        self.prepare_capture(true)?;
        let still = self.extract_now(true, HistoryUse::Ignore)?;
        let shown = self.extract_now(true, HistoryUse::Read)?;
        self.draw_settled(still, shown, true)
    }

    /// The same from another place, without the UI.
    pub fn draw_settled_picture_from(&mut self, view: &Transform) -> Result<Picture> {
        self.prepare_capture(true)?;
        let replaced = self.look_from(view);
        let still = self.extract_now(true, HistoryUse::Ignore);
        self.set_viewer_camera(replaced);
        let still = still?;
        self.draw_settled(still.clone(), still, false)
    }

    /// Every frame drawn from now on takes `frame_sec` and goes to the sink.
    pub fn start_recording_frames(&mut self, recording: FrameRecording) -> Result<()> {
        self.require_graphics()?;
        self.stop_recording_frames();
        let replaced_camera = recording.view.as_ref().map(|view| self.look_from(view));
        self.frame_recording = Some(RunningRecording {
            frame_sec: recording.frame_sec,
            next_frame: Instant::now(),
            sink: recording.sink,
            replaced_camera,
        });
        Ok(())
    }

    pub fn is_recording_frames(&self) -> bool {
        self.frame_recording.is_some()
    }

    pub fn stop_recording_frames(&mut self) {
        let recording = self.frame_recording.take();
        if let Some(camera) = recording.and_then(|recording| recording.replaced_camera) {
            self.set_viewer_camera(camera);
        }
    }

    pub(in super::super) fn give_picture_to_recording(&mut self) -> Result<()> {
        if self.frame_recording.is_none() {
            return Ok(());
        }
        let picture = self.read_picture()?;
        let given = match &mut self.frame_recording {
            Some(recording) => (recording.sink)(picture),
            None => Ok(()),
        };
        if let Err(error) = given {
            log::error!("The recording of frames stopped: {}", error.message);
            self.stop_recording_frames();
        }
        Ok(())
    }

    /// Poses follow what tools have changed since the last tick.
    pub(super) fn prepare_capture(&mut self, wait_for_assets: bool) -> Result<()> {
        self.require_graphics()?;
        if self.is_minimized() {
            let message = "the window is minimized, so nothing is drawn";
            return Err(Error::refused(message));
        }
        if wait_for_assets {
            // An engine that only answers requests runs no frame between a saved file and its capture.
            self.take_in_changed_files();
            if let Some(graphics) = &mut self.graphics {
                graphics.thread.renderer_mut().finish_passes(&*self.files)?;
            }
        }
        let time = self
            .world
            .resource::<FixedTime>()
            .cloned()
            .unwrap_or_default();
        self.world.set_resource(FixedTime {
            delta_sec: 0.0,
            pause: TimePause::ByTools,
            speed: 0.0,
            real_time: false,
            deterministic: wait_for_assets,
            ..time
        });
        let ran = self.run_stages(|stage| stage == SystemStage::Animation);
        self.world.set_resource(time);
        ran
    }

    /// Whether the graphics card has all that the first picture of the scene shows.
    pub(in crate::runtime) fn prepare_first_picture(&mut self) -> Result<bool> {
        if self.graphics.is_none() || self.is_minimized() {
            return Ok(true);
        }
        let scene = self.extract_now(false, HistoryUse::Ignore)?;
        let room = if self.divided_level().is_whole() {
            Room::WholeLevel
        } else {
            Room::LevelInParts
        };
        let Some(graphics) = &mut self.graphics else {
            return Ok(true);
        };
        let renderer = graphics.thread.renderer_mut();
        let code = self.loading.scene_surface_code();
        let has_code = renderer.prepare_surface_code(code, &*self.files);
        let has_all = renderer.prepare_assets(&scene, &self.assets)? && has_code;
        if has_all {
            renderer.leave_room(room);
        }
        Ok(has_all)
    }

    /// What a picture taken now would show, for tools that look for something in it.
    pub fn picture_scene(&mut self) -> Result<RenderScene> {
        self.extract_now(false, HistoryUse::Read)
    }

    /// The scene of the last tick.
    pub(super) fn extract_now(
        &mut self,
        wait_for_assets: bool,
        history: HistoryUse,
    ) -> Result<RenderScene> {
        self.world.sync_transforms();
        self.world.update_active_camera();
        let shown = self
            .world
            .resource::<FrameTime>()
            .copied()
            .unwrap_or_default();
        self.world.set_resource(FrameTime {
            latest_tick: self.simulation.tick,
            interpolation_alpha: 1.0,
            ..shown
        });
        let request = self.frame_request(wait_for_assets, history);
        if let Some(extractor) = self.world.service_mut::<RenderExtractor>() {
            extractor.request(request);
        }
        let ran = self.run_stages(|stage| stage == SystemStage::Extract);
        self.world.set_resource(shown);
        ran?;
        self.world
            .service_mut::<RenderExtractor>()
            .and_then(RenderExtractor::take_scene)
            .ok_or_else(|| Error::new(ErrorCode::Internal, "no scene was made of the world"))
    }

    fn draw_alone(&mut self, scene: RenderScene) -> Result<()> {
        self.finish_picture()?;
        if let Some(order) = self.order_picture(scene)? {
            let graphics = self.graphics.as_mut().ok_or_else(no_renderer)?;
            let renderer = graphics.thread.renderer_mut();
            renderer.draw(&order.scene, &order.assets, order.size)?;
            renderer.end_frame(None)?;
        }
        Ok(())
    }

    /// `still` is drawn until nothing changes any more, and then `shown` once.
    fn draw_settled(
        &mut self,
        mut still: RenderScene,
        mut shown: RenderScene,
        with_ui: bool,
    ) -> Result<Picture> {
        const CAPTURE_CUT: u64 = 0x9E37_79B9_7F4A_7C15;
        self.captures += 1;
        // The picture is a cut, and the next frame of the game is a cut back.
        let cut_key = self.captures.wrapping_mul(CAPTURE_CUT);
        for scene in [&mut still, &mut shown] {
            scene.camera_cut_key = cut_key;
            scene.post_process.force_instant_exposure = true;
        }
        let size = self.picture_size();
        let graphics = self.graphics.as_mut().ok_or_else(no_renderer)?;
        graphics
            .thread
            .renderer_mut()
            .settle(&still, &self.assets, size)?;
        if with_ui {
            self.update_ui(0.0);
            self.draw_alone(shown)?;
        } else {
            graphics.last_camera = Some(shown.camera);
            graphics
                .thread
                .renderer_mut()
                .draw(&shown, &self.assets, size)?;
            graphics.thread.renderer_mut().end_frame(None)?;
        }
        self.read_picture()
    }

    /// Returns the camera of the tools as it was.
    fn look_from(&mut self, view: &Transform) -> ViewerCamera {
        let active = self.world.resource::<ActiveCamera>();
        let lens = active
            .and_then(|active| self.world.get::<Projection>(active.entity?))
            .cloned()
            .unwrap_or_default();
        let camera = self.viewer_camera_mut();
        let replaced = camera.clone();
        camera.enabled = true;
        camera.lens = Projection {
            kind: ProjectionKind::Perspective,
            ..lens
        };
        camera.stand_at(view.position, view.rotation);
        replaced
    }

    fn set_viewer_camera(&mut self, mut camera: ViewerCamera) {
        let shown = self.viewer_camera_mut();
        camera.cut_serial = shown.cut_serial.wrapping_add(1);
        *shown = camera;
    }
}
