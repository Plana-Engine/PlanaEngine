//! Videos, pictures of keys, and nodes over a point of the game world.

use plana_core::asset_path::TexturePath;
use plana_core::math::{Mat4, Vec4, WorldPosition};
use plana_core::reflect::Reflect;
use plana_core::ui_draw::UiShape;
use plana_ui::components::{ImageNode, NodeRuntime};
use plana_ui::resources::UiCamera;
use plana_ui::{UiFrame, UiShownVideo, UiVideoFrame};
use plana_world::input::InputPrompts;
use plana_world::world::World;
use plana_world::{Resource, ViewModel};

use crate::support::{TestUi, assert_vec_near, at, frame, id};

const VIDEO_SCREEN: &str = r#"{"schema_version": 5, "screen": "tutorial", "entities": [
    {"name": "clip", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "640px", "height": "360px"},
      "VideoNode": {"video": "game://videos/tutorial.mp4", "loop": true, "finished_action": "tutorial.done"}}}]}"#;

#[test]
fn a_video_node_shows_its_video_with_the_pictures_it_is_given() {
    let mut test = TestUi::new();
    test.allow_actions(&["tutorial.done"]);
    test.load(VIDEO_SCREEN);
    test.update();
    let clip = test.entity("clip");
    let expected = [UiShownVideo {
        node: clip,
        video: "game://videos/tutorial.mp4".to_owned(),
        r#loop: true,
        finished_action: Some(id("tutorial.done")),
    }];
    assert_eq!(test.ui.shown_videos(), expected);
    assert_eq!(test.commands(), []);

    let frame = UiVideoFrame {
        brightness_texture: 5,
        chroma_blue_texture: 6,
        chroma_red_texture: 7,
    };
    test.ui.set_video_frames([(clip, frame)]);
    test.update();
    assert_eq!(test.ui.shown_videos(), expected);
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
        r#"{"schema_version": 5, "screen": "prompt", "entities": [{"name": "prompt", "components": {
          "Node": {"width": "48px", "height": "48px"}, "ImageNode": {}, "InputPrompt": {"action": "interact"}}}]}"#,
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

#[derive(Clone, Debug, Reflect, Resource, ViewModel)]
struct PromptViewModel {
    position: WorldPosition,
    open: bool,
}

const ANCHORED_SCREEN: &str = r#"{"schema_version": 5, "screen": "prompt", "entities": [
    {"name": "prompt", "components": {
      "Node": {"position_type": "Absolute", "width": "100px", "height": "40px"},
      "Panel": {"style": "panel"},
      "UiWorldAnchor": {"max_distance_m": 10.0},
      "UiBind": {"bindings": [{"to": "UiWorldAnchor.position", "from": "PromptViewModel.position"}]}}},
    {"name": "icon", "components": {
      "Node": {"position_type": "Absolute", "left": "10px", "top": "10px", "width": "20px", "height": "20px"},
      "Panel": {"style": "button"},
      "ChildOf": {"parent": "prompt"}}}]}"#;

/// Looks down -Z and sees 90 degrees from top to bottom on a 16:9 display.
fn camera_at(position: WorldPosition) -> UiCamera {
    UiCamera {
        position,
        relative_view_projection: Mat4::from_cols(
            Vec4::new(9.0 / 16.0, 0.0, 0.0, 0.0),
            Vec4::new(0.0, 1.0, 0.0, 0.0),
            Vec4::new(0.0, 0.0, -1.0, -1.0),
            Vec4::new(0.0, 0.0, -0.1, 0.0),
        ),
    }
}

struct Anchored(TestUi);

impl Anchored {
    fn new() -> Self {
        let prompt = PromptViewModel {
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
        self.0.game_mut::<PromptViewModel>().position = WorldPosition::new(x, y, z);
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
    let endless = r#"{"UiWorldAnchor": {"max_distance_m": 0}}"#;
    anchored.0.set(prompt, endless);
    assert!(anchored.is_shown_at(-500.0));
}

#[test]
fn an_anchor_binds_only_a_position() {
    let mut anchored = Anchored::new();
    let screen = ANCHORED_SCREEN.replace("PromptViewModel.position", "PromptViewModel.open");
    let error = anchored.0.load_error(&screen);
    assert!(error.contains("UiWorldAnchor.position"), "{error}");
}
