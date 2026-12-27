//! What the pointer means in the world of a game that runs without a window.

use plana_core::angle::Degrees;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_core::string_id::StringId;
use plana_gameplay::player::PlayerInputs;
use plana_platform::input::{InputFrame, KeyCode};
use plana_platform::input_actions::{PointerState, ResolvedInputActions};
use plana_runtime::runtime::GameViewArea;
use plana_ui::components::NodeRuntime;
use plana_world::components::{Camera, Projection, ProjectionKind, Transform};
use plana_world::entity::EntityId;

use crate::arena::{Disk, Play};

const MIDDLE: Vec2 = Vec2::new(400.0, 200.0);
const INSIDE: Vec2 = Vec2::new(10.0, 10.0);

/// A camera 10 m up that looks straight down, in a window of 800 x 400 pixels.
fn start() -> (Play, EntityId) {
    let mut play = Play::on(Disk::with_menu(), |config| {
        config.platform.window.width = 800;
        config.platform.window.height = 400;
    });
    let camera = play.world.spawn("PointerCamera");
    let place = Transform {
        position: WorldPosition::new(100.0, 10.0, -50.0),
        rotation: quat_from_pitch_yaw_roll_deg(Vec3::new(-90.0, 0.0, 0.0)),
        ..Transform::default()
    };
    play.world.insert(camera, place);
    let on_top = Camera {
        order: 100,
        ..Camera::default()
    };
    play.world.insert(camera, on_top);
    let lens = Projection {
        kind: ProjectionKind::Orthographic,
        orthographic_height_m: 20.0,
        ..Projection::default()
    };
    play.world.insert(camera, lens);
    play.frames(2);
    (play, camera)
}

impl Play {
    fn point(&mut self, pointer: Option<Vec2>, presses: bool) -> ResolvedInputActions {
        let mut frame = InputFrame {
            pointer_position: pointer,
            ..InputFrame::default()
        };
        frame.keys.down.set(KeyCode::MouseLeft, presses);
        self.platform().inject_input(frame);
        self.frames(1);
        self.world.resource::<PlayerInputs>().unwrap().slots[0].clone()
    }
    fn pointer_at(&mut self, x: f32, y: f32) -> Option<PointerState> {
        self.point(Some(Vec2::new(x, y)), false).pointer
    }
    fn show_screen(&mut self, components: Json) {
        let node = json_object! { "Name": "node", "Components": components };
        let screen = json_object! {
            "SchemaVersion": 5, "Screen": "hud", "Entities": Json::from(vec![node]),
        };
        let path = "game://ui/hud.ui.json";
        self.ui_mut().load_screen(path, &screen, None).unwrap();
        self.frames(2);
    }
}

/// Where the ray meets the ground, as X and Z.
#[track_caller]
fn assert_meets_ground_at(pointer: Option<PointerState>, x: f64, z: f64) {
    let pointer = pointer.expect("the pointer is over the game");
    let distance = -pointer.ray_origin.y / f64::from(pointer.ray_direction.y);
    let met = pointer.ray_origin + pointer.ray_direction.as_dvec3() * distance;
    assert!(
        (met.x - x).abs() < 1.0e-3 && (met.z - z).abs() < 1.0e-3,
        "{met:?}"
    );
}

#[test]
fn the_pointer_is_a_ray_through_its_pixel() {
    let (mut play, camera) = start();
    // The view is 40 m wide and 20 m high, with -Z at its top.
    let middle = play.pointer_at(MIDDLE.x, MIDDLE.y);
    assert_eq!(middle.unwrap().pixels, MIDDLE);
    assert!(!middle.unwrap().over_ui);
    assert_meets_ground_at(middle, 100.0, -50.0);
    assert_meets_ground_at(play.pointer_at(0.0, 0.0), 80.0, -60.0);

    let lens = play.world.get_mut::<Projection>(camera).unwrap();
    lens.kind = ProjectionKind::Perspective;
    lens.fov_y_deg = Degrees(90.0);
    play.frames(1);
    assert_meets_ground_at(play.pointer_at(MIDDLE.x, 0.0), 100.0, -60.0);
}

#[test]
fn there_is_no_pointer_outside_the_view_or_without_a_camera() {
    let (mut play, camera) = start();
    let is_over_game = |play: &mut Play, x, y| play.pointer_at(x, y).is_some();
    assert!(is_over_game(&mut play, INSIDE.x, INSIDE.y));
    assert_eq!(play.point(None, false).pointer, None);
    assert!(!is_over_game(&mut play, 800.0, 10.0));
    assert!(!is_over_game(&mut play, 10.0, -1.0));

    play.set_game_view_area(None);
    assert!(!is_over_game(&mut play, INSIDE.x, INSIDE.y));
    // The right half of the window shows the game, in pictures of that size.
    play.set_game_view_area(Some(GameViewArea {
        min: Vec2::new(0.5, 0.0),
        size: Vec2::new(0.5, 1.0),
    }));
    assert!(!is_over_game(&mut play, 399.0, 100.0));
    assert_eq!(play.game_view_size(), Vec2::new(400.0, 400.0));
    let in_view = play.pointer_at(600.0, 100.0).unwrap().pixels;
    assert_eq!(in_view, Vec2::new(200.0, 100.0));
    assert_eq!(play.game_view_to_window(in_view), Vec2::new(600.0, 100.0));
    play.set_game_view_area(Some(GameViewArea::default()));

    play.world.despawn(camera);
    play.frames(1);
    assert!(!is_over_game(&mut play, INSIDE.x, INSIDE.y));
}

#[test]
fn the_pointer_knows_that_it_is_over_the_ui_which_keeps_its_press() {
    let (mut play, _) = start();
    let fire = json_object! { "Actions": json_object! {
        "fire": Json::from(vec![Json::from("MouseLeft")]),
    } };
    let contexts = json_object! { "Contexts": json_object! { "Default": fire } };
    play.patch_tuning("input_bindings", &contexts).unwrap();
    play.show_screen(json_object! {
        "Node": json_object! { "PositionType": "Absolute", "Width": "50%", "Height": "100%" },
        "Button": json_object! { "Style": "button" },
    });
    let mut click = |x| {
        let seen = play.point(Some(Vec2::new(x, 200.0)), true);
        play.point(None, false);
        let fires = seen.is_action_down(StringId::new("fire"));
        (seen.pointer.unwrap().over_ui, fires)
    };
    assert_eq!(click(100.0), (true, false));
    assert_eq!(click(700.0), (false, true));
}

#[test]
fn ui_at_a_place_in_the_world_sits_there_and_is_clicked() {
    let (mut play, _) = start();
    let place = vec![Json::from(105.0), Json::from(0.0), Json::from(-50.0)];
    play.show_screen(json_object! {
        "Node": json_object! { "PositionType": "Absolute", "Width": "40px", "Height": "40px" },
        "Button": json_object! { "Style": "button" },
        "UiWorldAnchor": json_object! { "Position": Json::from(place) },
    });
    let ui = play.ui().world();
    let node: &NodeRuntime = ui.expect(ui.find_by_name("node").unwrap());
    assert!(node.shown);
    let middle = node.position_pixels + node.size_pixels * 0.5;
    assert!(
        (middle - Vec2::new(500.0, 200.0)).length() < 0.01,
        "{middle:?}"
    );
    assert!(play.pointer_at(middle.x, middle.y).unwrap().over_ui);
}

#[test]
fn a_replay_gives_the_recorded_rays_and_not_the_live_ones() {
    let (mut play, _) = start();
    let x_of = |tick: u8| 100.0 + f32::from(tick) * 7.3;
    let played: Vec<_> = (0..8)
        .map(|tick| play.pointer_at(x_of(tick), 50.0))
        .collect();
    assert!(played[7].is_some());
    let recording = play.build_replay().unwrap();
    play.start_replay(&recording, None).unwrap();
    play.frames(2);
    for expected in played {
        assert_eq!(play.pointer_at(5.0, 5.0), expected);
    }
}
