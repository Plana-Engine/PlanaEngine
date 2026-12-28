//! What moves, scales, turns and fades nodes: transforms, opacity, transitions and clips of keys.

use plana_core::angle::Radians;
use plana_core::math::{Vec2, Vec4};
use plana_ui::components::{
    Panel, UiAnimationPose, UiAnimationRuntime, UiEasing, UiOpacity, UiTransform, UiTransition,
    UiTransitionRuntime, UiTransitionValues,
};
use plana_world::entity::EntityId;

use crate::support::{TestUi, assert_near, assert_vec_near, at, id};

const STYLES: &str = r#"{
  "palette": {"red": [1, 0, 0, 1], "blue": [0, 0, 1, 1], "teal": [0.1, 0.7, 0.6, 0.9], "white": [1, 1, 1, 1]},
  "panel_styles": {
    "red": {"background_color": "red"}, "blue": {"background_color": "blue"}, "teal": {"background_color": "teal"}, "white": {"background_color": "white"},
    "bare": {}}
}"#;
const RED: Vec4 = Vec4::new(1.0, 0.0, 0.0, 1.0);

/// Nodes in here start at 100, 100.
fn spawn_root(test: &mut TestUi) -> EntityId {
    test.spawn(
        r#"{"Node": {"width": "100%", "height": "100%", "padding.left": "100px", "padding.top": "100px",
            "align_items": "FlexStart"}}"#,
    )
}

fn add_box(test: &mut TestUi, parent: EntityId, width: f32, height: f32) -> EntityId {
    let node = format!(
        r#"{{"Node": {{"width": "{width}px", "height": "{height}px", "flex_shrink_factor": 0}}}}"#
    );
    test.spawn_in(parent, &node)
}

/// A box of 100 pixels whose middle is at 150, 150.
struct Moved {
    test: TestUi,
    node: EntityId,
}

impl Moved {
    fn new(components: &str) -> Self {
        let mut test = TestUi::with_styles(STYLES);
        let root = spawn_root(&mut test);
        let node = add_box(&mut test, root, 100.0, 100.0);
        test.set(node, components);
        Self { test, node }
    }
    /// Where the middle is after this time.
    fn center_after(&mut self, delta_sec: f64) -> Vec2 {
        self.test.update_after(delta_sec);
        self.test.placed(self.node).draw_center_pixels
    }
    fn pose(&self) -> UiAnimationPose {
        let animation: &UiAnimationRuntime = self.test.get(self.node);
        animation.run.unwrap().pose
    }
    fn transition(&self) -> UiTransitionValues {
        let transition: &UiTransitionRuntime = self.test.get(self.node);
        transition.run.unwrap().shown
    }
}

fn quarter_turn() -> Radians {
    Radians(std::f32::consts::FRAC_PI_2)
}

#[test]
fn a_transform_changes_a_node_and_its_children_after_layout() {
    let mut test = TestUi::new();
    let root = spawn_root(&mut test);
    let parent = add_box(&mut test, root, 200.0, 100.0);
    let child = add_box(&mut test, parent, 50.0, 50.0);
    test.set(
        parent,
        r#"{"UiTransform": {"translation_pixels": [50, 0], "scale": [2, 2], "rotation": 90}}"#,
    );
    test.update();
    assert_eq!(test.placed(parent).position_pixels, at(100.0, 100.0));
    assert_eq!(test.placed(child).position_pixels, at(100.0, 100.0));
    assert_vec_near(test.placed(parent).draw_center_pixels, at(250.0, 150.0));
    assert_eq!(test.placed(parent).draw_scale, at(2.0, 2.0));
    assert_vec_near(test.placed(child).draw_center_pixels, at(300.0, 0.0));
    assert_eq!(test.placed(child).draw_scale, at(2.0, 2.0));
    assert_near(test.placed(child).draw_rotation.0, quarter_turn().0);

    test.world().remove::<UiTransform>(parent);
    test.update();
    assert_vec_near(test.placed(child).draw_center_pixels, at(125.0, 125.0));
    assert_eq!(test.placed(child).draw_rotation.0, 0.0);
}

#[test]
fn a_turned_panel_is_scaled_about_its_middle() {
    let mut test = TestUi::with_styles(STYLES);
    let root = spawn_root(&mut test);
    let panel = add_box(&mut test, root, 200.0, 100.0);
    test.set(
        panel,
        r#"{"Panel": {"style": "red"}, "UiTransform": {"scale": [0.5, 0.5], "rotation": 45}}"#,
    );
    test.update();
    assert_eq!(test.commands().len(), 1);
    let rect = test.rect(0);
    assert_vec_near(rect.min, at(150.0, 125.0));
    assert_vec_near(rect.size, at(100.0, 50.0));
    assert_near(rect.rotation.0, quarter_turn().0 / 2.0);
}

#[test]
fn opacity_multiplies_down_the_tree_and_a_transparent_node_draws_nothing() {
    let mut test = TestUi::with_styles(STYLES);
    let root = spawn_root(&mut test);
    let parent = add_box(&mut test, root, 200.0, 100.0);
    let child = add_box(&mut test, parent, 50.0, 50.0);
    test.set(parent, r#"{"UiOpacity": {"value": 0.5}}"#);
    test.set(
        child,
        r#"{"Panel": {"style": "white"}, "UiOpacity": {"value": 0.5}}"#,
    );
    test.update();
    assert_eq!(test.placed(child).draw_opacity, 0.25);
    assert_eq!(test.commands().len(), 1);
    assert_eq!(test.color(0) >> 24, 64);

    test.set(parent, r#"{"UiOpacity": {"value": 0}}"#);
    test.update();
    assert_eq!(test.commands(), []);
}

#[test]
fn a_transition_eases_to_a_new_opacity_and_transform() {
    let mut moved = Moved::new(
        r#"{"UiOpacity": {"value": 1}, "UiTransform": {},
            "UiTransition": {"duration_sec": 1, "easing": "Linear"}}"#,
    );
    moved.test.update();
    assert_eq!(moved.transition().opacity, 1.0);

    let node = moved.node;
    let away = r#"{"UiOpacity": {"value": 0}, "UiTransform": {"translation_pixels": [100, 0]}}"#;
    moved.test.set(node, away);
    moved.test.update_after(0.5);
    assert_eq!(moved.transition().opacity, 1.0);
    assert_vec_near(moved.center_after(0.5), at(200.0, 150.0));
    assert_near(moved.transition().opacity, 0.5);
    assert_vec_near(moved.transition().translation_pixels, at(50.0, 0.0));
    assert_near(moved.test.placed(node).draw_opacity, 0.5);

    // It turns around where it is.
    moved.test.set(node, r#"{"UiOpacity": {"value": 1}}"#);
    moved.test.update_after(0.0);
    moved.test.update_after(0.5);
    assert_near(moved.transition().opacity, 0.75);
    moved.test.update_after(10.0);
    assert_eq!(moved.transition().opacity, 1.0);
    assert_vec_near(moved.transition().translation_pixels, at(100.0, 0.0));
}

#[test]
fn a_transition_eases_the_colors_of_styles_and_fades_one_that_is_gone() {
    let mut moved = Moved::new(
        r#"{"Panel": {"style": "red"}, "UiTransition": {"duration_sec": 1, "easing": "Linear"}}"#,
    );
    let node = moved.node;
    moved.test.update();
    assert_eq!(moved.transition().fill_color, RED);

    let mut half_way_to = |style: &str| {
        moved.test.world().get_mut::<Panel>(node).unwrap().style = id(style);
        moved.test.update_after(0.0);
        moved.test.update_after(0.5);
        let shown = (moved.transition().fill_color, moved.test.commands().len());
        moved.test.update_after(1.0);
        shown
    };
    let (color, drawn) = half_way_to("blue");
    assert_eq!(color, Vec4::new(0.5, 0.0, 0.5, 1.0));
    assert_eq!(drawn, 1);
    let (color, _) = half_way_to("bare");
    assert_eq!(color, Vec4::new(0.0, 0.0, 1.0, 0.5));
    assert_eq!(moved.transition().fill_color.w, 0.0);
    assert_eq!(moved.test.commands(), []);
}

#[test]
fn a_color_fades_out_in_the_time_of_the_transition_at_every_frame_rate() {
    for frames_per_sec in [30, 60, 144] {
        let mut moved = Moved::new(
            r#"{"Panel": {"style": "teal"}, "UiTransition": {"duration_sec": 1, "easing": "EaseOut"}}"#,
        );
        moved.test.update();
        let panel = moved.test.world().get_mut::<Panel>(moved.node);
        panel.unwrap().style = id("bare");
        for _ in 0..=frames_per_sec + 1 {
            moved.test.update_after(1.0 / f64::from(frames_per_sec));
        }
        assert_eq!(moved.transition().fill_color.w, 0.0);
    }
}

#[test]
fn each_easing_is_somewhere_else_at_half_of_the_time() {
    for (easing, expected) in [
        ("Linear", 0.5),
        ("EaseIn", 0.25),
        ("EaseOut", 0.75),
        ("EaseInOut", 0.5),
    ] {
        let mut moved = Moved::new(&format!(
            r#"{{"UiOpacity": {{"value": 0}}, "UiTransition": {{"duration_sec": 1, "easing": "{easing}"}}}}"#
        ));
        moved.test.update_after(0.0);
        moved.test.set(moved.node, r#"{"UiOpacity": {"value": 1}}"#);
        moved.test.update_after(0.0);
        moved.test.update_after(0.5);
        assert_near(moved.transition().opacity, expected);
    }
}

#[test]
fn transforms_opacity_and_transitions_are_read_from_json() {
    let moved = Moved::new(
        r#"{"UiTransform": {"translation_pixels": [4, 5], "scale": [2, 3], "rotation": 30},
            "UiOpacity": {"value": 0.25}, "UiTransition": {"duration_sec": 0.5, "easing": "EaseInOut"}}"#,
    );
    let transform: &UiTransform = moved.test.get(moved.node);
    assert_eq!(transform.translation_pixels, at(4.0, 5.0));
    assert_eq!(transform.scale, at(2.0, 3.0));
    assert_eq!(transform.rotation.0, 30.0);
    assert_eq!(moved.test.get::<UiOpacity>(moved.node).value, 0.25);
    let transition: &UiTransition = moved.test.get(moved.node);
    assert_eq!(transition.duration_sec, 0.5);
    assert_eq!(transition.easing, UiEasing::EaseInOut);
}

/// A second to the right by 100 pixels.
const TO_THE_RIGHT: &str = r#""keys": [{"time_sec": 0, "translation_pixels": [0, 0]},
    {"time_sec": 1, "translation_pixels": [100, 0], "easing": "Linear"}]"#;

#[test]
fn a_clip_moves_a_node_between_its_keys_and_holds_the_last_one() {
    let mut clip = Moved::new(&format!(r#"{{"UiAnimation": {{{TO_THE_RIGHT}}}}}"#));
    assert_vec_near(clip.center_after(0.0), at(150.0, 150.0));
    assert_vec_near(clip.center_after(0.5), at(200.0, 150.0));
    assert_vec_near(clip.center_after(0.5), at(250.0, 150.0));
    assert_vec_near(clip.center_after(10.0), at(250.0, 150.0));
}

#[test]
fn a_looping_clip_starts_over_after_its_last_key() {
    let mut clip = Moved::new(&format!(
        r#"{{"UiAnimation": {{"loop": true, {TO_THE_RIGHT}}}}}"#
    ));
    clip.center_after(0.0);
    assert_vec_near(clip.center_after(1.25), at(175.0, 150.0));
}

#[test]
fn a_clip_without_autoplay_holds_its_last_key_until_it_is_replayed() {
    let mut clip = Moved::new(&format!(
        r#"{{"UiAnimation": {{"autoplay": false, "loop": true, {TO_THE_RIGHT}}}}}"#
    ));
    clip.center_after(0.0);
    assert_vec_near(clip.center_after(0.25), at(250.0, 150.0));
    let node = clip.node;
    clip.test
        .set(node, r#"{"UiAnimation": {"replay_trigger": 1}}"#);
    assert_vec_near(clip.center_after(0.0), at(150.0, 150.0));
    assert_vec_near(clip.center_after(1.25), at(175.0, 150.0));
}

#[test]
fn the_easing_of_a_key_shapes_the_move_to_it() {
    let mut clip = Moved::new(
        r#"{"UiAnimation": {"keys": [{"time_sec": 0, "translation_pixels": [0, 0], "easing": "EaseIn"},
            {"time_sec": 1, "translation_pixels": [100, 0]}, {"time_sec": 2, "translation_pixels": [0, 0]}]}}"#,
    );
    clip.center_after(0.0);
    assert_vec_near(clip.center_after(0.5), at(175.0, 150.0));
    assert_vec_near(clip.center_after(1.0), at(200.0, 150.0));
}

#[test]
fn a_clip_scales_turns_and_fades_a_node_with_its_children() {
    let mut clip = Moved::new(
        r#"{"UiAnimation": {"keys": [{"time_sec": 0}, {"time_sec": 1, "scale": [2, 2], "rotation": 90, "opacity": 0,
            "easing": "Linear"}]}}"#,
    );
    let node = clip.node;
    let child = add_box(&mut clip.test, node, 10.0, 10.0);
    clip.center_after(0.0);
    clip.center_after(0.5);
    for entity in [node, child] {
        let placed = clip.test.placed(entity);
        assert_vec_near(placed.draw_scale, at(1.5, 1.5));
        assert_near(placed.draw_rotation.0, quarter_turn().0 / 2.0);
        assert_near(placed.draw_opacity, 0.5);
    }
}

#[test]
fn a_clip_comes_on_top_of_the_transform_and_opacity_of_its_node() {
    let mut clip = Moved::new(
        r#"{"UiTransform": {"translation_pixels": [0, 50]}, "UiOpacity": {"value": 0.5},
            "UiAnimation": {"keys": [{"time_sec": 0},
                {"time_sec": 1, "translation_pixels": [100, 0], "opacity": 0, "easing": "Linear"}]}}"#,
    );
    clip.center_after(0.0);
    assert_vec_near(clip.center_after(0.5), at(200.0, 200.0));
    assert_near(clip.test.placed(clip.node).draw_opacity, 0.25);
}

#[test]
fn a_clip_eases_colors_in_place_of_those_of_the_style() {
    let mut clip = Moved::new(
        r#"{"Panel": {"style": "red"}, "UiAnimation": {"keys": [
            {"time_sec": 0, "fill_color": [1, 0, 0, 1], "border_color": [0, 0, 0, 1], "text_color": [1, 1, 1, 1]},
            {"time_sec": 1, "fill_color": [0, 0, 1, 1], "border_color": [1, 1, 1, 1], "text_color": [0, 0, 0, 1],
             "easing": "Linear"}]}}"#,
    );
    clip.center_after(0.0);
    clip.center_after(0.5);
    let pose = clip.pose();
    assert_eq!(pose.fill_color, Some(Vec4::new(0.5, 0.0, 0.5, 1.0)));
    let gray = Some(Vec4::new(0.5, 0.5, 0.5, 1.0));
    assert_eq!([pose.border_color, pose.text_color], [gray; 2]);
    assert_eq!(clip.test.commands().len(), 1);
    assert_eq!(clip.test.color(0), 0xff80_0080);
}

#[test]
fn a_key_without_a_color_keeps_that_of_the_keys_around_it() {
    let mut clip = Moved::new(
        r#"{"UiAnimation": {"keys": [{"time_sec": 0, "fill_color": [1, 0, 0, 1]},
            {"time_sec": 1, "scale": [2, 2], "easing": "Linear"},
            {"time_sec": 2, "fill_color": [0, 0, 1, 1], "easing": "Linear"}]}}"#,
    );
    clip.center_after(0.0);
    clip.center_after(1.0);
    assert_eq!(clip.pose().fill_color, Some(RED));
    clip.center_after(0.5);
    let half_way = Some(Vec4::new(0.5, 0.0, 0.5, 1.0));
    assert_eq!(clip.pose().fill_color, half_way);
    assert_eq!(clip.pose().text_color, None);
    assert_eq!(clip.test.commands().len(), 1);

    let mut late = Moved::new(
        r#"{"UiAnimation": {"keys": [{"time_sec": 0},
            {"time_sec": 1, "fill_color": [0, 0, 1, 1], "easing": "Linear"}]}}"#,
    );
    late.center_after(0.0);
    let blue = Some(Vec4::new(0.0, 0.0, 1.0, 1.0));
    assert_eq!(late.pose().fill_color, blue);
}

#[test]
fn a_clip_without_keys_changes_nothing() {
    let mut clip = Moved::new(r#"{"UiAnimation": {"keys": []}}"#);
    assert_vec_near(clip.center_after(0.0), at(150.0, 150.0));
    let placed = clip.test.placed(clip.node);
    assert_eq!(
        (placed.draw_scale, placed.draw_opacity),
        (Vec2::splat(1.0), 1.0)
    );
    assert_eq!(clip.test.commands(), []);
}

#[test]
fn a_transition_goes_on_while_its_target_moves_every_frame() {
    let mut test = TestUi::new();
    let node = test.spawn(
        r#"{"Node": {"width": "100px", "height": "100px"}, "UiTransform": {},
            "UiTransition": {"duration_sec": 0.2, "easing": "Linear"}}"#,
    );
    test.update();
    for step in 1..=60 {
        let x = step * 2;
        test.set(
            node,
            &format!(r#"{{"UiTransform": {{"translation_pixels": [{x}, 0]}}}}"#),
        );
        test.update();
    }
    let transition: &UiTransitionRuntime = test.get(node);
    let shown = transition.run.unwrap().shown.translation_pixels.x;
    // The target went from 0 to 120 in a second, five times as long as the transition takes.
    assert!(shown > 40.0, "still at {shown}");
}

#[test]
fn a_clip_starts_when_its_node_shows() {
    let mut test = TestUi::new();
    let node = test.spawn(
        r#"{"Node": {"width": "100px", "height": "100px"}, "Visibility": {"value": "Hidden"},
            "UiAnimation": {"keys": [{"time_sec": 0}, {"time_sec": 1, "translation_pixels": [100, 0]}]}}"#,
    );
    test.update();
    test.update_after(5.0);
    test.set(node, r#"{"Visibility": {"value": "Inherited"}}"#);
    test.update_after(0.0);
    assert!(test.placed(node).shown);
    let clip: &UiAnimationRuntime = test.get(node);
    assert_eq!(clip.run.unwrap().pose.translation_pixels, Vec2::ZERO);
}
