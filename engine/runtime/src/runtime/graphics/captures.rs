//! Pictures of the world for tools: one at a time, or every frame of a recording.

use std::time::{Duration, Instant};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_platform::build_info::BuildInfo;
use plana_render::Picture;
use plana_render::camera::Projection as RenderProjection;
use plana_render::scene::RenderScene;
use plana_render_extract::{HistoryUse, RenderExtractor, ViewerCamera};
use plana_world::components::{Name, Projection, ProjectionKind, SequencePlayerRuntime, Transform};
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, FrameTime, TimePause};
use plana_world::world_systems::ActiveCamera;

use super::super::Runtime;

pub const CAPTURE_METADATA_VERSION: i64 = 2;

/// What makes the look of the camera's view.
const VIEW_COMPONENTS: [&str; 5] = [
    "Transform",
    "Camera",
    "Projection",
    "Exposure",
    "DepthOfField",
];

pub(super) fn no_renderer() -> Error {
    let message = "a picture needs an engine that was started with a renderer";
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
        if self.graphics.is_none() {
            return Err(no_renderer());
        }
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
    fn prepare_capture(&mut self, wait_for_assets: bool) -> Result<()> {
        if self.graphics.is_none() {
            return Err(no_renderer());
        }
        if self.is_minimized() {
            let message = "the window is minimized, so nothing is drawn";
            return Err(Error::new(ErrorCode::Refused, message));
        }
        if wait_for_assets && let Some(graphics) = &mut self.graphics {
            graphics.renderer.finish_passes(&*self.files)?;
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
            ..time.clone()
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
        let Some(graphics) = &mut self.graphics else {
            return Ok(true);
        };
        graphics.renderer.prepare_assets(&scene, &self.assets)
    }

    /// The scene of the last tick.
    fn extract_now(&mut self, wait_for_assets: bool, history: HistoryUse) -> Result<RenderScene> {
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
        self.draw(scene)?;
        match &mut self.graphics {
            Some(graphics) => graphics.renderer.end_frame(None),
            None => Ok(()),
        }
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
        graphics.renderer.settle(&still, &self.assets, size)?;
        if with_ui {
            self.update_ui(0.0);
            self.draw_alone(shown)?;
        } else {
            graphics.renderer.draw(&shown, &self.assets, size)?;
            graphics.renderer.end_frame(None)?;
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

    fn set_viewer_camera(&mut self, camera: ViewerCamera) {
        let shown = self.viewer_camera_mut();
        let cut_serial = shown.cut_serial.wrapping_add(1);
        *shown = ViewerCamera {
            cut_serial,
            ..camera
        };
    }

    /// What a picture shows and how the engine was set, to write beside it.
    pub fn capture_metadata(&mut self) -> Json {
        let build = BuildInfo::read();
        let camera = self.world.update_active_camera();
        let camera = camera.map_or(Json::Null, |camera| {
            let all = self.world.entity_to_json(camera, FieldFilter::Saved);
            let mut components = Json::object();
            for name in VIEW_COMPONENTS {
                let fields = all.get("Components").get(name);
                if !fields.is_null() {
                    components.set(name, fields.clone());
                }
            }
            let name = self.world.get::<Name>(camera);
            json_object! {
                "Uuid": self.uuid_text(camera),
                "Name": name.map_or("", |name| name.name.as_str()),
                "Components": components,
            }
        });
        let mut sequences = Json::array();
        for (entity, run) in &self
            .world
            .query::<(plana_world::entity::EntityId, &SequencePlayerRuntime)>()
        {
            if run.started {
                sequences.push(json_object! {
                    "Uuid": self.uuid_text(entity), "TimeSec": run.time_sec, "Playing": run.playing,
                });
            }
        }
        let mut tuning = Json::object();
        for slot in self.world.tunings() {
            let values = self.world.tuning_to_json(slot.name, FieldFilter::Editable);
            tuning.set(slot.name, values);
        }
        json_object! {
            "Version": CAPTURE_METADATA_VERSION,
            "Build": json_object! {
                "Commit": build.commit, "Dirty": build.dirty, "Config": build.config,
            },
            "GameModule": self.game_name().unwrap_or_default(),
            "Scene": self.scene_path().unwrap_or_default(),
            "UnsavedSceneEditEntities": self.scene.edits.len(),
            "MaterialOverrides": self.material_overrides().len(),
            "Frame": self.stats.frames,
            "SimTick": self.simulation.tick,
            "RandomSeed": self.world.entities().seed(),
            "FixedTickHz": self.config.tick_hz,
            "SimPaused": self.simulation.paused,
            "TimeSec": self.rewind_position().current_sec,
            "DrawnCamera": self.drawn_camera_json(),
            "Camera": camera,
            "Sequences": sequences,
            "Tuning": tuning,
        }
    }

    fn uuid_text(&self, entity: plana_world::entity::EntityId) -> String {
        let uuid = self.world.entities().uuid(entity);
        uuid.map_or_else(String::new, |uuid| uuid.to_string())
    }

    /// The camera of the last picture.
    fn drawn_camera_json(&self) -> Json {
        let camera = self
            .graphics
            .as_ref()
            .and_then(|graphics| graphics.last_camera);
        let Some(camera) = camera else {
            return Json::Null;
        };
        let (orthographic, fov_y_deg, height_m) = match camera.projection {
            RenderProjection::Perspective { fov_y_radians } => {
                (false, fov_y_radians.to_degrees(), 0.0)
            }
            RenderProjection::Orthographic { height_m } => (true, 0.0, height_m),
        };
        json_object! {
            "Position": camera.world_origin.to_json(FieldFilter::Saved),
            "Forward": camera.forward.to_json(FieldFilter::Saved),
            "Up": camera.up.to_json(FieldFilter::Saved),
            "Orthographic": orthographic,
            "FovYDeg": fov_y_deg,
            "OrthographicHeightM": height_m,
        }
    }
}
