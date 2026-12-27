//! Films of the player for people who judge how it moves.
//!
//! `scripts/capture/motion_variants.py` films the variants of `PLANA_MOTION_VARIANTS_DIR` into the folders
//! `<id>.movie` of `PLANA_MOTION_RESULT_DIR`, each with what happens in every frame beside it (`<id>.timeline.json`).

use std::cell::Cell;
use std::env;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use plana_agent::film_folder::FilmFolder;
use plana_audio::Frame;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Vec3, WorldPosition};
use plana_render::Picture;
use plana_runtime::runtime::FrameRecording;
use plana_runtime::sounds::Audio;
use plana_world::components::{Projection, Transform};

use super::body::Body;
use super::measure::TICK_SEC;
use super::stick::{BACK, FORWARD, Gait, RIGHT, Stick};
use super::variants::MotionVariant;
use super::{LANE_START_Z_M, LANE_X_M, start_at};
use crate::session::Session;

const PICTURE_SIZE: (u32, u32) = (480, 270);
const CAMERA_OFFSET_M: DVec3 = DVec3::new(2.6, 1.3, -2.4);
const LOOK_AT_HEIGHT_M: f32 = 0.9;
/// Of the way to its place beside the player, in a tick.
const CAMERA_FOLLOWS: f64 = 0.12;

const LANE_START: [f64; 3] = [LANE_X_M, 0.05, LANE_START_Z_M];
/// With 10 m of the lane behind the player.
const LANE_MIDDLE: [f64; 3] = [LANE_X_M, 0.05, LANE_START_Z_M - 10.0];

struct Film {
    session: Session,
    folder: FilmFolder,
    newest: Rc<Cell<Option<Picture>>>,
    sound: Vec<Frame>,
    segments: Vec<Json>,
    frames: Vec<Json>,
    /// From the capsule. `None` at a cut.
    hips_before: Option<DVec3>,
}

fn rounded(value: f64) -> f64 {
    (value * 100.0).round() / 100.0
}

impl Film {
    fn new(mut session: Session, variant: &MotionVariant, folder: &Path) -> Self {
        variant.apply(&mut session).unwrap();
        session
            .patch_tuning("debug_draw", &json_object! {"Locomotion": true})
            .unwrap();
        session.ticks(10);
        Self {
            session,
            folder: FilmFolder::create(folder, TICK_SEC).unwrap(),
            newest: Rc::default(),
            sound: Vec::new(),
            segments: Vec::new(),
            frames: Vec::new(),
            hips_before: None,
        }
    }

    fn stop_recording(&mut self) {
        self.session.stop_recording_frames();
        let (world, _) = self.session.world_and_edits();
        let audio = world.service_mut::<Audio>().unwrap();
        self.sound.append(&mut audio.engine.take_recording());
    }

    /// Cuts to the player, who stands there.
    fn start(&mut self, at: [f64; 3], scenarios: &[&str]) {
        self.stop_recording();
        start_at(&mut self.session, at, 0.0);
        let view = self.view_from(self.camera_goal());
        let game_camera = self.session.named("PlayerCamera");
        let lens = self.session.get::<Projection>(game_camera).clone();
        let viewer = self.session.viewer_camera_mut();
        viewer.enabled = true;
        viewer.stand_at(view.position, view.rotation);
        viewer.lens = lens;

        let given = self.newest.clone();
        let recording = FrameRecording {
            frame_sec: TICK_SEC,
            view: None,
            sink: Box::new(move |picture| {
                given.set(Some(picture));
                Ok(())
            }),
        };
        self.session.start_recording_frames(recording).unwrap();
        let (world, _) = self.session.world_and_edits();
        let audio = world.service_mut::<Audio>().unwrap();
        audio.engine.start_recording();
        self.name(scenarios);
    }

    /// What the frames from here on show.
    fn name(&mut self, scenarios: &[&str]) {
        let names = scenarios.iter().map(|&name| name.into()).collect();
        self.segments.push(json_object! {
            "Scenarios": Json::Array(names),
            "FirstFrame": self.folder.frame_count(),
        });
        self.hips_before = None;
    }

    fn camera_goal(&self) -> WorldPosition {
        self.session.at() + CAMERA_OFFSET_M
    }
    fn view_from(&self, position: WorldPosition) -> Transform {
        let mut view = Transform {
            position,
            ..Transform::default()
        };
        let player = self.session.at().translated(Vec3::UP * LOOK_AT_HEIGHT_M);
        view.look_at(player, Vec3::UP);
        view
    }
    fn follow_player(&mut self) {
        let stands = self.session.viewer_camera().pose.as_ref().unwrap().position;
        let step = self.camera_goal().offset_from(stands) * CAMERA_FOLLOWS;
        let view = self.view_from(stands + step);
        self.session.viewer_camera_mut().pose = Some(view);
    }

    fn hold(&mut self, stick: Stick) {
        for tick in 0..stick.ticks {
            stick.hold_a_tick(&mut self.session, stick.jumps && tick == 0);
            let picture = self.newest.take().expect("every tick is drawn");
            let session = &mut self.session;
            self.folder
                .add(&picture, || session.capture_metadata())
                .unwrap();
            self.tell_of_frame();
            self.follow_player();
        }
    }
    fn tell_of_frame(&mut self) {
        let body = Body::read(&self.session);
        let foot_cm = |side: usize| rounded(100.0 * body.legs[side].ankle_above_ground_m);
        let hips = body.hips - body.capsule;
        let pop_m = self
            .hips_before
            .map_or(0.0, |before| (hips - before).length());
        self.frames.push(json_object! {
            "LeftFootCm": foot_cm(0),
            "RightFootCm": foot_cm(1),
            "SpeedMps": rounded(body.capsule_speed_mps()),
            "Animation": body.animation.as_str(),
            "BodyPopCm": rounded(100.0 * pop_m),
        });
        self.hips_before = Some(hips);
    }

    fn walk_until(&mut self, z: f64) {
        for _ in 0..600 {
            if self.session.at().z <= z {
                return;
            }
            self.hold(Stick::toward(FORWARD, Gait::Walk, 1));
        }
        panic!("the player did not arrive at z = {z} m");
    }

    fn play_all(&mut self) {
        let walk = |toward, ticks| Stick::toward(toward, Gait::Walk, ticks);
        let sprint = |toward, ticks| Stick::toward(toward, Gait::Sprint, ticks);
        let jump = |stick| Stick {
            jumps: true,
            ..stick
        };
        self.start(LANE_START, &["walk_start", "walk", "walk_stop"]);
        self.hold(walk(FORWARD, 240));
        self.hold(Stick::let_go(120));

        for (name, before, after) in [
            ("walk_turn90", walk(FORWARD, 90), walk(RIGHT, 120)),
            ("sprint_turn180", sprint(FORWARD, 90), sprint(BACK, 120)),
            ("sprint_turn90", sprint(FORWARD, 90), sprint(RIGHT, 120)),
        ] {
            self.start(LANE_MIDDLE, &[name]);
            self.hold(before);
            self.hold(after);
        }
        self.start(LANE_MIDDLE, &["sprint_start180", "sprint_stop"]);
        self.hold(Stick::let_go(30));
        self.hold(sprint(BACK, 120));
        self.hold(Stick::let_go(90));

        self.start(LANE_START, &[]);
        self.hold(Stick::let_go(30));
        self.name(&["jump_stand"]);
        self.hold(jump(Stick::let_go(150)));
        self.hold(Stick::let_go(30));
        self.hold(walk(FORWARD, 120));
        self.name(&["jump_walk"]);
        self.hold(jump(walk(FORWARD, 150)));
        self.start(LANE_START, &[]);
        self.hold(Stick::let_go(30));
        self.hold(sprint(FORWARD, 120));
        self.name(&["jump_sprint"]);
        self.hold(jump(sprint(FORWARD, 150)));

        self.start([-7.0, 0.05, -1.0], &["stairs_up_walk"]);
        self.walk_until(-7.0);
        self.start([-15.0, 0.05, -6.0], &["slope20_up_walk"]);
        self.walk_until(-12.5);
    }

    fn finish(mut self, timeline: &Path) {
        self.stop_recording();
        self.folder.finish(self.sound).unwrap();
        let told = json_object! {
            "FrameSec": TICK_SEC,
            "Segments": Json::Array(self.segments),
            "Frames": Json::Array(self.frames),
        };
        std::fs::write(timeline, told.to_canonical_text()).unwrap();
    }
}

#[test]
fn every_motion_variant_is_filmed() {
    let folder = env::var_os("PLANA_MOTION_VARIANTS_DIR").map(PathBuf::from);
    let results = env::var_os("PLANA_MOTION_RESULT_DIR").map(PathBuf::from);
    let (Some(folder), Some(results)) = (folder, results) else {
        println!("no folder of variants was given to film");
        return;
    };
    let variants = MotionVariant::read_folder(&folder);
    assert!(!variants.is_empty(), "the folder has no variant");
    for variant in variants {
        let movie = results.join(format!("{}.movie", variant.id));
        if movie.exists() {
            std::fs::remove_dir_all(&movie).unwrap();
        }
        let session = Session::drawn(PICTURE_SIZE).expect("films need a graphics card");
        let mut film = Film::new(session, &variant, &movie);
        film.play_all();
        film.finish(&movie.with_extension("timeline.json"));
    }
}

#[test]
fn a_film_shows_the_player_walk_and_tells_what_happens() {
    let Some(session) = Session::drawn((160, 90)) else {
        return;
    };
    let folder = tempfile::tempdir().unwrap();
    let movie = folder.path().join("follow.movie");
    let variant = MotionVariant::committed("motion_matching_o3de_follow");
    let mut film = Film::new(session, &variant, &movie);
    film.start(LANE_START, &["walk_start"]);
    film.hold(Stick::toward(FORWARD, Gait::Walk, 12));
    film.name(&["walk"]);
    film.hold(Stick::toward(FORWARD, Gait::Walk, 3));
    let timeline = folder.path().join("follow.timeline.json");
    film.finish(&timeline);

    let read = |file: &Path| Json::parse(&std::fs::read(file).unwrap()).unwrap();
    let told = read(&timeline);
    assert_eq!(told.get("Frames").elements().len(), 15);
    let last = &told.get("Frames").elements()[14];
    assert!(last.get("SpeedMps").as_f64().unwrap() > 0.2, "{last:?}");
    let segments = told.get("Segments").elements();
    assert_eq!(segments[1].get("FirstFrame").as_u64(), Some(12));
    let description = read(&movie.join("movie.json"));
    assert_eq!(description.get("FrameCount").as_u64(), Some(15));
    let picture = |frame| std::fs::read(movie.join(format!("frame_{frame:06}.png"))).unwrap();
    assert_ne!(picture(1), picture(14));
}
