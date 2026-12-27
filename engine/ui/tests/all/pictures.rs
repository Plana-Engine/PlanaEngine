//! Videos, pictures of keys, and nodes over a point of the game world.

use std::cell::{Cell, RefCell};
use std::rc::Rc;

use plana_core::asset_path::TexturePath;
use plana_core::math::{Mat4, Vec4, WorldPosition};
use plana_core::reflect::Reflect;
use plana_core::string_id::StringId;
use plana_core::ui_draw::UiShape;
use plana_ui::components::{ImageNode, NodeRuntime};
use plana_ui::resources::UiCamera;
use plana_ui::{UiFrame, UiVideoFrame};
use plana_world::Resource;
use plana_world::entity::EntityId;
use plana_world::input::InputPrompts;
use plana_world::world::World;

use crate::support::{TestUi, assert_vec_near, at, frame, id};

const VIDEO_SCREEN: &str = r#"{"SchemaVersion": 5, "Screen": "tutorial", "Entities": [
    {"Name": "clip", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "100px", "Top": "100px", "Width": "640px", "Height": "360px"},
      "VideoNode": {"Video": "game://videos/tutorial.mp4", "Loop": true, "FinishedAction": "tutorial.done"}}}]}"#;

#[test]
fn a_video_node_draws_the_picture_of_the_player_in_every_frame() {
    type Played = (EntityId, String, bool, StringId);
    let played: Rc<RefCell<Vec<Played>>> = Rc::default();
    let picture: Rc<Cell<Option<UiVideoFrame>>> = Rc::default();
    let (record, current) = (played.clone(), picture.clone());
    let mut test = TestUi::with(&[], |config| {
        config.play_video = Some(Box::new(move |play| {
            let video = play.video.to_owned();
            record
                .borrow_mut()
                .push((play.node, video, play.r#loop, play.finished_action.clone()));
            current.get()
        }));
    });
    test.allow_actions(&["tutorial.done"]);
    test.load(VIDEO_SCREEN);
    test.update();
    let video = "game://videos/tutorial.mp4".to_owned();
    let expected = (test.entity("clip"), video, true, id("tutorial.done"));
    assert_eq!(*played.borrow(), std::slice::from_ref(&expected));
    assert!(test.commands().is_empty());

    picture.set(Some(UiVideoFrame {
        brightness_texture: 5,
        chroma_blue_texture: 6,
        chroma_red_texture: 7,
    }));
    test.update();
    assert_eq!(*played.borrow(), [expected.clone(), expected]);
    let [command] = test.commands() else {
        panic!("{:?}", test.commands());
    };
    assert_eq!(command.texture, 5);
    let UiShape::Video {
        rect,
        chroma_blue_texture,
        chroma_red_texture,
    } = &command.shape
    else {
        panic!("{:?}", command.shape);
    };
    assert_eq!([*chroma_blue_texture, *chroma_red_texture], [6, 7]);
    assert_eq!(rect.size, at(640.0, 360.0));
}

#[test]
fn the_action_after_a_video_is_one_that_the_game_handles() {
    let mut test = TestUi::new();
    let error = test.load_error(VIDEO_SCREEN);
    assert!(error.contains("tutorial.done"), "{error}");
    test.allow_actions(&["tutorial.done"]);
    test.load(VIDEO_SCREEN);
}

#[test]
fn an_input_prompt_shows_the_picture_of_its_action_for_the_device_in_use() {
    let mut test = TestUi::new();
    test.game = Some(World::new(0));
    test.load(
        r#"{"SchemaVersion": 5, "Screen": "prompt", "Entities": [{"Name": "prompt", "Components": {
          "Node": {"Width": "48px", "Height": "48px"}, "ImageNode": {}, "InputPrompt": {"Action": "interact"}}}]}"#,
    );
    let shown = |test: &TestUi| test.of::<ImageNode>("prompt").image.clone();
    test.update();
    assert_eq!(shown(&test), "");
    for image in [
        "engine://ui/input_prompts/keyboard/e.png",
        "engine://ui/input_prompts/xbox/west.png",
    ] {
        let mut prompts = InputPrompts::default();
        prompts
            .action_images
            .insert(id("interact"), TexturePath::new(image));
        test.game.as_mut().unwrap().set_resource(prompts);
        test.update();
        assert_eq!(shown(&test), image);
    }
    let game = test.game.as_mut().unwrap();
    game.set_resource(InputPrompts::default());
    test.update();
    assert_eq!(shown(&test), "");
}

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Prompt {
    position: WorldPosition,
    open: bool,
}

const ANCHORED_SCREEN: &str = r#"{"SchemaVersion": 5, "Screen": "prompt", "Entities": [
    {"Name": "prompt", "Components": {
      "Node": {"PositionType": "Absolute", "Width": "100px", "Height": "40px"},
      "Panel": {"Style": "panel"},
      "UiWorldAnchor": {"MaxDistanceM": 10.0},
      "UiBind": {"Bindings": [{"To": "UiWorldAnchor.Position", "From": "Prompt.Position"}]}}},
    {"Name": "icon", "Components": {
      "Node": {"PositionType": "Absolute", "Left": "10px", "Top": "10px", "Width": "20px", "Height": "20px"},
      "Panel": {"Style": "button"},
      "ChildOf": {"Parent": "prompt"}}}]}"#;

/// Looks down -Z and sees 90 degrees from top to bottom on a 16:9 display.
fn camera_at(position: WorldPosition) -> UiCamera {
    UiCamera {
        position,
        relative_view_projection: Mat4([
            Vec4::new(9.0 / 16.0, 0.0, 0.0, 0.0),
            Vec4::new(0.0, 1.0, 0.0, 0.0),
            Vec4::new(0.0, 0.0, -1.0, -1.0),
            Vec4::new(0.0, 0.0, -0.1, 0.0),
        ]),
    }
}

struct Anchored(TestUi);

impl Anchored {
    fn new() -> Self {
        let prompt = Prompt {
            position: WorldPosition::default(),
            open: false,
        };
        let mut test = TestUi::new().with_game(prompt);
        test.load(ANCHORED_SCREEN);
        Self(test)
    }
    /// Seen by a camera there, or by none.
    fn show(&mut self, camera: Option<WorldPosition>, point: [f64; 3]) -> &NodeRuntime {
        let [x, y, z] = point;
        self.0.game_mut::<Prompt>().position = WorldPosition::new(x, y, z);
        self.0.update_with(&UiFrame {
            camera: camera.map(camera_at),
            ..frame()
        });
        self.0.of("prompt")
    }
    fn is_shown_at(&mut self, z: f64) -> bool {
        let camera = Some(WorldPosition::default());
        self.show(camera, [0.0, 0.0, z]).shown
    }
}

#[test]
fn an_anchored_node_sits_over_its_point_of_the_world_with_its_children() {
    let camera = Some(WorldPosition::default());
    let mut anchored = Anchored::new();
    let prompt = anchored.show(camera, [0.0, 0.0, -5.0]);
    assert!(prompt.shown);
    assert_vec_near(prompt.position_pixels, at(910.0, 520.0));
    let icon: &NodeRuntime = anchored.0.of("icon");
    assert!(icon.shown);
    assert_vec_near(icon.position_pixels, at(920.0, 530.0));

    let prompt = anchored.show(camera, [2.0, 5.0, -5.0]);
    assert_vec_near(prompt.position_pixels, at(1126.0, -20.0));
    let prompt = anchored.show(camera, [2.0, 0.0, -5.0]);
    assert_vec_near(prompt.position_pixels, at(1126.0, 520.0));
}

#[test]
fn an_anchored_node_hides_behind_the_camera_and_past_its_distance() {
    let mut anchored = Anchored::new();
    assert!(!anchored.is_shown_at(5.0));
    assert!(!anchored.0.of::<NodeRuntime>("icon").shown);
    assert!(!anchored.is_shown_at(-10.5));
    assert!(anchored.is_shown_at(-10.0));

    let far = WorldPosition::new(100_000.0, 0.0, 100_000.0);
    let prompt = anchored.show(Some(far), [100_000.0, 0.0, 99_995.0]);
    assert!(prompt.shown);
    assert_vec_near(prompt.position_pixels, at(910.0, 520.0));
    assert!(!anchored.show(None, [0.0, 0.0, -5.0]).shown);

    let prompt = anchored.0.entity("prompt");
    let endless = r#"{"UiWorldAnchor": {"MaxDistanceM": 0}}"#;
    anchored.0.set(prompt, endless);
    assert!(anchored.is_shown_at(-500.0));
}

#[test]
fn an_anchor_binds_only_a_position() {
    let mut anchored = Anchored::new();
    let screen = ANCHORED_SCREEN.replace("Prompt.Position", "Prompt.Open");
    let error = anchored.0.load_error(&screen);
    assert!(error.contains("UiWorldAnchor.Position"), "{error}");
}
