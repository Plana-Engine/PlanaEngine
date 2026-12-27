//! The camera of a person who looks around apart from the game, and a camera of the scene that flies.

use plana_core::math::{Vec2, WorldPosition};
use plana_platform::input::{InputFrame, KeyCode};
use plana_runtime::config::HeadlessClock;
use plana_runtime::runtime::InputOwner;
use plana_world::components::{Camera, FreeFlyCamera, Transform};
use plana_world::entity::EntityId;

use crate::arena::{ARENA, CAVE, Play};

impl Play {
    fn add_flying_camera(&mut self) -> EntityId {
        let camera = self.world.spawn("Flying");
        self.world.insert(camera, Transform::at(1.0, 2.0, 3.0));
        let shown = Camera {
            order: 100,
            ..Camera::default()
        };
        self.world.insert(camera, shown);
        self.world.insert(camera, FreeFlyCamera::default());
        camera
    }
    fn height_m(&self, camera: EntityId) -> f64 {
        self.world.expect::<Transform>(camera).position.y
    }
    fn viewer_place(&self) -> Option<WorldPosition> {
        let pose = self.viewer_camera().pose.as_ref();
        pose.map(|pose| pose.position)
    }
    fn fly_up(&mut self) {
        let mut input = InputFrame {
            injected: true,
            ..InputFrame::default()
        };
        input.keys.down.insert(KeyCode::MouseRight);
        input.keys.down.insert(KeyCode::KeyE);
        self.platform().inject_input(input);
        self.draw_frame();
    }
}

#[test]
fn the_viewer_camera_flies_apart_from_the_scene() {
    let mut play = Play::new();
    let camera = play.add_flying_camera();
    play.viewer_camera_mut().enabled = true;
    let placed = play.draw_frame();
    assert_eq!(placed.camera.world_origin.y, 2.0);
    assert_eq!(play.viewer_place().unwrap().y, 2.0);

    play.fly_up();
    let flown = play.viewer_place().unwrap();
    assert!(flown.y > 2.0 + 1.0e-4);
    let report = play.inspect_part("runtime").unwrap();
    let height = report.get("ViewerCamera").get("Position").elements()[1].as_f64();
    assert_eq!(height, Some(flown.y));
    assert_eq!(play.height_m(camera), 2.0);
    let scene = play.draw_frame();
    assert_eq!(scene.camera.world_origin, flown);
    assert_eq!(scene.camera_cut_key, placed.camera_cut_key);

    play.viewer_camera_mut().enabled = false;
    let game = play.draw_frame();
    assert_eq!(game.camera.world_origin.y, 2.0);
    assert_ne!(game.camera_cut_key, placed.camera_cut_key);
    play.fly_up();
    assert!(play.height_m(camera) > 2.0 + 1.0e-4);
    assert_eq!(play.viewer_place(), Some(flown));
}

#[test]
fn the_viewer_camera_remembers_its_place_in_every_scene() {
    let mut play = Play::new();
    play.viewer_camera_mut().enabled = true;
    play.draw_frame();
    play.fly_up();
    let in_arena = play.viewer_place();
    assert!(in_arena.is_some());

    play.load_scene(ARENA).unwrap();
    assert_eq!(play.viewer_place(), in_arena);
    play.load_scene(CAVE).unwrap();
    assert_eq!(play.viewer_place(), None);
    play.draw_frame();
    assert_ne!(play.viewer_place(), None);
    play.load_scene(ARENA).unwrap();
    assert_eq!(play.viewer_place(), in_arena);
}

#[test]
fn the_viewer_camera_stands_where_it_stood_when_the_scene_is_saved_under_another_name() {
    const COPY: &str = "game://scenes/copy.scene.json";
    let mut play = Play::new();
    play.viewer_camera_mut().enabled = true;
    play.draw_frame();
    play.fly_up();
    let stood = play.viewer_place();
    play.save_scene(COPY).unwrap();
    play.continue_scene_in(COPY, &[]);
    play.load_scene(CAVE).unwrap();
    play.load_scene(COPY).unwrap();
    assert_eq!(play.viewer_place(), stood);
}

#[test]
fn a_flying_camera_moves_at_its_own_speed_and_only_for_the_game() {
    let mut play = Play::new();
    let camera = play.add_flying_camera();
    play.frames(1);
    let set_speed = |play: &mut Play, speed_mps| {
        let controls = play.world.get_mut::<FreeFlyCamera>(camera).unwrap();
        controls.move_speed_mps = speed_mps;
    };
    set_speed(&mut play, 0.0);
    play.fly_up();
    assert_eq!(play.height_m(camera), 2.0);
    set_speed(&mut play, 6.0);
    play.fly_up();
    assert!((play.height_m(camera) - 2.1).abs() < 1.0e-6);

    play.set_input_owner(InputOwner::Tools);
    play.fly_up();
    assert!((play.height_m(camera) - 2.1).abs() < 1.0e-6);
}

#[test]
fn mouse_movement_of_frames_without_a_tick_turns_the_flying_camera_in_the_next_one() {
    let turned = |frame_sec: f64, frames: u64, pixels: f32| {
        let mut play =
            Play::with(|config| config.headless_clock = HeadlessClock::FrameSec(frame_sec));
        let camera = play.add_flying_camera();
        play.frames(4);
        for _ in 0..frames {
            let mut input = InputFrame {
                look_delta: Vec2::new(pixels, 0.0),
                injected: true,
                ..InputFrame::default()
            };
            input.keys.down.insert(KeyCode::MouseRight);
            play.platform().inject_input(input);
            play.frames(1);
        }
        play.world.expect::<Transform>(camera).rotation
    };
    let each_tick = turned(1.0 / 60.0, 4, 6.0);
    let in_parts = turned(1.0 / 240.0, 16, 1.5);
    assert!(
        each_tick.dot(in_parts) > 1.0 - 1.0e-6,
        "{each_tick:?}, {in_parts:?}"
    );
}
