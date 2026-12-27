use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_editor::PlayState;
use plana_platform::input::KeyCode;
use plana_world::components::Transform;

use crate::yard::{YARD, Yard, entity, scene, yard as yard_scene};

const PIXEL_SEC_MARGIN: f64 = 0.05;

impl Yard {
    /// A place on the ruler: its share of the time that shows, between the half thumbs at both ends.
    fn on_ruler(&self, share: f32) -> Vec2 {
        let ruler = self.node("timeline_scrub");
        let width = ruler.size_pixels.x - 2.0;
        ruler.min_pixels + Vec2::new(1.0 + share * width, ruler.size_pixels.y * 0.5)
    }
    fn settle_rewind(&mut self) {
        for frame in 0..60 {
            if frame > 0 && !self.commands.runtime().rewind_position().seeking {
                return;
            }
            self.step(1);
        }
        panic!("the rewind does not end");
    }
    fn now_sec(&self) -> f64 {
        self.commands.runtime().rewind_position().current_sec
    }
    fn played_sec(&self) -> f64 {
        self.commands.runtime().rewind_position().length_sec
    }
    fn play_state(&mut self) -> PlayState {
        let mut editor = self.editor.borrow_mut();
        editor.act(&mut self.commands, |cx, _| cx.play_state())
    }
    fn rewind_by(&mut self, node: &str) {
        self.click(node);
        self.settle_rewind();
    }
    #[track_caller]
    fn assert_now(&self, wanted_sec: f64, margin_sec: f64) {
        let now = self.now_sec();
        assert!(
            (now - wanted_sec).abs() <= margin_sec,
            "{now} s, not {wanted_sec} s"
        );
    }
}

#[test]
fn a_paused_play_is_rewound_by_the_ruler_the_buttons_and_f7() {
    const SHOWN_SEC: f64 = 30.0;
    // Every frame runs one tick, so the longest ticks play 40 s in the fewest frames.
    let mut yard = Yard::with_files(&[(YARD, &yard_scene())], |config| config.tick_hz = 10);
    assert!(!yard.shows("timeline_scrub"));
    yard.click("tab_timeline");
    assert!(yard.shows("timeline_scrub"));
    assert!(!yard.shows("timeline_scroll"));

    yard.click("timeline_play");
    assert_eq!(yard.play_state(), PlayState::Playing);
    while yard.played_sec() < 40.0 {
        yard.step(1);
    }
    yard.click("timeline_play");
    assert_eq!(yard.play_state(), PlayState::Paused);
    yard.step(1);
    let played = yard.played_sec();
    assert!(yard.shows("timeline_scroll"));
    let tick = yard.commands.runtime().config().tick_sec();
    let margin = PIXEL_SEC_MARGIN + tick;

    // The time that shows followed the play to its end: the middle of the ruler is 15 s before it.
    let mut start = played - SHOWN_SEC;
    yard.click_at(yard.on_ruler(0.5), &[]);
    yard.settle_rewind();
    yard.assert_now(start + 15.0, margin);
    assert_eq!(yard.played_sec(), played);
    assert_eq!(yard.play_state(), PlayState::Paused);
    // The line over the tracks stands where the ruler's playhead is.
    let area = yard.node("timeline_playhead_area");
    let share = ((yard.now_sec() - start) / SHOWN_SEC) as f32;
    let line = yard.node("timeline_playhead").min_pixels.x + 1.0;
    assert!((line - area.min_pixels.x - area.size_pixels.x * share).abs() <= 1.0);

    // The mouse wheel over the page moves the shown time by 3 s a step toward the start.
    yard.turn_wheel(yard.middle_of("page_timeline"), 2.0);
    start -= 6.0;
    yard.click_at(yard.on_ruler(0.5), &[]);
    yard.settle_rewind();
    yard.assert_now(start + 15.0, margin);

    // While the ruler is held, the scene already shows each moment that the pointer passes.
    let (from, to) = (yard.on_ruler(0.25), yard.on_ruler(0.75));
    yard.point(from, true, true, &[]);
    for _ in 0..10 {
        yard.point(from, true, false, &[]);
    }
    yard.assert_now(start + 7.5, margin);
    for _ in 0..10 {
        yard.point(to, true, false, &[]);
    }
    yard.assert_now(start + 22.5, margin);
    yard.point(to, false, true, &[]);
    yard.settle_rewind();
    let rewound = yard.now_sec();
    yard.assert_now(start + 22.5, margin);

    yard.press(KeyCode::F7, &[]);
    yard.settle_rewind();
    yard.assert_now(rewound - tick, 1.0e-6);
    yard.rewind_by("timeline_step_forward");
    yard.assert_now(rewound, 1.0e-6);
    yard.rewind_by("timeline_step_back");
    yard.assert_now(rewound - tick, 1.0e-6);

    // The start comes into view: the ruler's middle is then 15 s.
    yard.rewind_by("timeline_to_start");
    assert_eq!(yard.now_sec(), 0.0);
    yard.click_at(yard.on_ruler(0.5), &[]);
    yard.settle_rewind();
    yard.assert_now(15.0, margin);
    yard.rewind_by("timeline_to_end");
    yard.assert_now(played, 1.0e-6);
    assert_eq!(yard.play_state(), PlayState::Paused);

    // F9 inside the recorded play goes one tick on, and keeps what comes after.
    yard.rewind_by("timeline_to_start");
    yard.press(KeyCode::F9, &[]);
    yard.settle_rewind();
    yard.assert_now(tick, 1.0e-6);
    assert_eq!(yard.played_sec(), played);
}

#[test]
fn a_cutscene_is_scrubbed_and_played_before_the_play() {
    const CUTSCENE: &str = "game://sequences/cutscene.sequence.json";
    const CAMERA: &str = "018f3a10-0000-4000-8000-0000000000c1";
    let camera = json_object! {
        "Transform": crate::yard::place(9.0, 9.0, 9.0),
        "Camera": json_object! { "IsActive": false, "Order": 1 },
        "Projection": json_object! { "FovYDeg": 45.0 },
    };
    let player = json_object! {
        "Transform": Json::object(),
        "SequencePlayer": json_object! {
            "Sequence": CUTSCENE,
            "Bindings": json_object! { "Camera": "ShotCamera" },
        },
    };
    let shot = scene(vec![
        entity(CAMERA, "ShotCamera", camera),
        entity("018f3a10-0000-4000-8000-0000000000c2", "Cutscene", player),
    ]);
    let sequence = Json::parse(
        r#"{"SchemaVersion": 1, "Tracks": [{"Name": "Camera", "Type": "Camera", "Keys": [
            {"TimeSec": 0.0, "Position": [0, 0, 0], "FovYDeg": 20},
            {"TimeSec": 2.0, "Position": [2, 0, 0], "FovYDeg": 60}]}]}"#
            .as_bytes(),
    )
    .unwrap();
    let mut yard = Yard::with_files(&[(YARD, &shot), (CUTSCENE, &sequence)], |_| {});
    yard.click("tab_timeline");
    let camera_x = |yard: &Yard| {
        let camera = yard.find(CAMERA);
        yard.world().get::<Transform>(camera).unwrap().position.x
    };
    let looks_around = |yard: &Yard| yard.commands.runtime().viewer_camera().enabled;
    assert!(looks_around(&yard));

    // The scene follows the held pointer in both directions, and the view looks through the camera of the cutscene.
    let (late, early) = (yard.on_ruler(0.75), yard.on_ruler(0.25));
    yard.point(late, true, true, &[]);
    yard.point(late, true, false, &[]);
    assert!((camera_x(&yard) - 1.5).abs() < 0.02);
    yard.point(early, true, false, &[]);
    yard.point(early, true, false, &[]);
    assert!((camera_x(&yard) - 0.5).abs() < 0.02);
    yard.point(early, false, true, &[]);
    yard.step(2);
    assert!(!looks_around(&yard));
    assert_eq!(yard.play_state(), PlayState::Editing);

    yard.click("timeline_play");
    yard.step(30);
    assert!(camera_x(&yard) > 0.7);
    assert_eq!(yard.play_state(), PlayState::Editing);
    yard.click("timeline_play");
    let held = camera_x(&yard);
    yard.step(5);
    assert_eq!(camera_x(&yard), held);

    // With the camera button off the view is the Editor's own again, while the cutscene still moves.
    yard.click("timeline_camera");
    assert!(looks_around(&yard));
    yard.click("timeline_to_end");
    yard.step(1);
    assert_eq!(camera_x(&yard), 2.0);

    yard.click("stop");
    assert_eq!(camera_x(&yard), 9.0);
}
