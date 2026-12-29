use plana_agent::EditSource;
use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Quat, Vec2, Vec3, WorldPosition};
use plana_editor::PlayState;
use plana_editor::viewport::mark_undrawn_entities;
use plana_render::settings::VisualizationMode;
use plana_render_extract::RenderTuning;
use plana_world::components::{
    Camera, DirectionalLight, Environment, GlobalTransform, Mesh, Name, Transform,
};
use plana_world::debug_draw::{DebugDraw, DebugDrawParams};

use crate::yard::{FIRST_LAMP, LAMP, POST, YARD, Yard, entity, place, scene, yard as yard_scene};

const LEFT: &str = "018f3a10-0000-4000-8000-0000000000b1";
const RIGHT: &str = "018f3a10-0000-4000-8000-0000000000b2";
const THIRD: &str = "018f3a10-0000-4000-8000-0000000000b3";
const EYE: WorldPosition = WorldPosition::new(0.0, 1.5, 6.0);

fn mesh(path: &str) -> Json {
    json_object! { "mesh_asset_path": path }
}
fn box_at(uuid: &str, name: &str, at: Json) -> Json {
    let components = json_object! { "Transform": at, "Mesh": mesh("engine://primitives/box") };
    entity(uuid, name, components)
}
/// Two boxes in front of the viewer, who looks at the middle between them.
fn two_boxes() -> Yard {
    let entities = [
        box_at(LEFT, "left", place(-1.5, 1.5, 0.0)),
        box_at(RIGHT, "right", place(1.5, 1.5, 0.0)),
    ];
    look_at(&scene(entities.into()))
}
fn look_at(scene: &Json) -> Yard {
    let mut yard = Yard::with_scene(scene);
    let viewer = yard.commands.runtime_mut().viewer_camera_mut();
    viewer.stand_at(EYE, Quat::IDENTITY);
    yard.step(2);
    yard
}
fn distance(a: WorldPosition, b: WorldPosition) -> f64 {
    a.distance_to(b)
}

impl Yard {
    fn at(&self, uuid: &str) -> Vec2 {
        self.pixels_of(self.place_of(uuid))
    }
    /// Beside the middle, which the gizmo of a selected entity covers.
    fn beside(&self, uuid: &str) -> Vec2 {
        self.at(uuid) + Vec2::new(-20.0, 20.0)
    }
    fn mouse(
        &mut self,
        at: Vec2,
        held: &[KeyCode],
        pressed: Option<KeyCode>,
        moved: Vec2,
        wheel: f32,
    ) {
        let mut frame = InputFrame {
            pointer_position: Some(at),
            look_delta: moved,
            scroll_delta: wheel,
            ..InputFrame::default()
        };
        frame.keys.down = held.iter().copied().collect();
        if let Some(button) = pressed {
            frame.keys.down.set(button, true);
            frame.keys.record(button, true);
        }
        self.commands.runtime_mut().platform().inject_input(frame);
        self.step(1);
    }
    fn drag_with(&mut self, from: Vec2, to: Vec2, held: &[KeyCode]) {
        self.point(from, true, true, held);
        self.point((from + to) * 0.5, true, false, held);
        self.point(to, true, false, held);
        self.point(to, false, true, held);
        self.step(1);
    }
    fn viewer(&self) -> Transform {
        let viewer = self.commands.runtime().viewer_camera();
        viewer.pose.clone().expect("the viewer camera is placed")
    }
    fn is_viewer_used(&self) -> bool {
        self.commands.runtime().viewer_camera().enabled
    }
    fn scale_of(&self, uuid: &str) -> Vec3 {
        self.world()
            .get::<Transform>(self.find(uuid))
            .unwrap()
            .scale
    }
    fn count_steps(&self) -> usize {
        self.commands.undo_stack().steps().len()
    }
    fn mode(&self) -> VisualizationMode {
        self.world().tuning::<RenderTuning>().visualization_mode
    }
    fn selected_one(&self) -> String {
        let selected = self.selected();
        assert_eq!(selected.len(), 1, "{}", self.status());
        selected[0].clone()
    }
    fn name_of(&self, uuid: &str) -> String {
        self.world().name_of(self.find(uuid)).to_owned()
    }
    fn has<T: plana_world::pool::Component>(&self, uuid: &str) -> bool {
        self.world().has::<T>(self.find(uuid))
    }
}

#[test]
fn a_click_selects_the_entity_drawn_there() {
    let mut yard = two_boxes();
    yard.click_at(yard.at(LEFT), &[]);
    assert_eq!(yard.selected(), [LEFT]);
    yard.click_at(yard.at(RIGHT), &[]);
    assert_eq!(yard.selected(), [RIGHT]);

    // The help window covers the boxes now.
    yard.press(KeyCode::F1, &[]);
    assert!(yard.shows("help_window"));
    yard.click_at(yard.middle_of("help_window"), &[]);
    assert_eq!(yard.selected(), [RIGHT]);
    yard.press(KeyCode::F1, &[]);

    let corner = yard.node("viewport_image").min_pixels + Vec2::new(3.0, 3.0);
    yard.click_at(corner, &[]);
    assert_eq!(yard.selected(), [""; 0]);
}

#[test]
fn a_click_passes_through_the_side_of_a_surface_that_is_not_drawn() {
    let click_through = |forward_turn_deg: f64, scale_x: f64| {
        let wall = json_object! {
            "Transform": json_object! {
                "position": Json::from(vec![0.0, 1.5, 3.0]),
                "rotation": Json::from(vec![forward_turn_deg, 0.0, 0.0]),
                "scale": Json::from(vec![scale_x, 1.0, 1.0]),
            },
            "Mesh": mesh("engine://primitives/plane"),
        };
        let entities = [
            box_at(LEFT, "box", place(0.0, 1.5, 0.0)),
            entity(RIGHT, "wall", wall),
        ];
        let mut yard = look_at(&scene(entities.into()));
        yard.click_at(yard.at(LEFT), &[]);
        yard.selected_one()
    };
    assert_eq!(click_through(90.0, 1.0), RIGHT);
    assert_eq!(click_through(-90.0, 1.0), LEFT);
    // A mirrored one shows the other side.
    assert_eq!(click_through(90.0, -1.0), LEFT);
    assert_eq!(click_through(-90.0, -1.0), RIGHT);
}

#[test]
fn another_click_at_the_same_place_selects_what_is_behind() {
    let entities = [
        box_at(LEFT, "front", place(0.0, 1.5, 0.0)),
        box_at(RIGHT, "behind", place(0.0, 1.5, -1.5)),
    ];
    let mut yard = look_at(&scene(entities.into()));
    let at = yard.beside(LEFT);
    yard.click_at(at, &[]);
    assert_eq!(yard.selected(), [LEFT]);
    // The second click of a double click means the same thing.
    yard.click_at(at, &[]);
    assert_eq!(yard.selected(), [LEFT]);
    yard.step(60);
    yard.click_at(at, &[]);
    assert_eq!(yard.selected(), [RIGHT]);
}

#[test]
fn a_drag_over_the_view_selects_what_stands_in_its_box() {
    let mut yard = two_boxes();
    let (left, right) = (yard.at(LEFT), yard.at(RIGHT));
    let around = Vec2::new(70.0, 70.0);
    yard.drag_with(left - around, right + around, &[]);
    let mut both = yard.selected();
    both.sort();
    assert_eq!(both, [LEFT, RIGHT]);
    yard.drag_with(right - around, right + around, &[]);
    assert_eq!(yard.selected(), [RIGHT]);
    yard.drag_with(left - around, left + around, &[KeyCode::LeftControl]);
    assert_eq!(yard.selected(), [RIGHT, LEFT]);
}

#[test]
fn control_adds_and_drops_parts_once_a_part_is_picked() {
    let mut yard = look_at(&yard_scene());
    let viewer = yard.commands.runtime_mut().viewer_camera_mut();
    viewer.stand_at(WorldPosition::new(2.0, 0.5, 5.0), Quat::IDENTITY);
    yard.step(2);
    let at = yard.beside(FIRST_LAMP);
    yard.click_at(at, &[]);
    assert_eq!(yard.selected(), [FIRST_LAMP]);
    yard.click_at(at, &[KeyCode::LeftControl]);
    assert_eq!(yard.selected(), [""; 0]);
}

#[test]
fn a_link_field_takes_the_entity_that_is_clicked() {
    let eye = json_object! {
        "Transform": place(0.0, 1.5, 9.0),
        "Camera": Json::object(),
        "DepthOfField": Json::object(),
    };
    let entities = [
        box_at(LEFT, "left", place(-1.5, 1.5, 0.0)),
        box_at(RIGHT, "right", place(1.5, 1.5, 0.0)),
        entity(THIRD, "eye", eye),
    ];
    let mut yard = look_at(&scene(entities.into()));
    yard.select(&[THIRD]);
    yard.search_details("focus target");
    let linked = |yard: &Yard| yard.row("Focus Target").value;
    let pick = yard.in_row("Focus Target", 1.0) - Vec2::new(20.0, 0.0);

    // Escape and a click beside the view give the pick up, so the next click there selects as always.
    yard.click_at(pick, &[]);
    yard.press(KeyCode::Escape, &[]);
    yard.click_at(yard.at(LEFT), &[]);
    assert_eq!(yard.selected(), [LEFT]);
    yard.select(&[THIRD]);
    assert_eq!(linked(&yard), "None");
    yard.click_at(pick, &[]);
    yard.click_at(yard.at(LEFT), &[]);
    yard.step(1);
    assert_eq!(yard.selected(), [THIRD]);
    assert_eq!(linked(&yard), "left");
    // The next click selects again.
    yard.click_at(yard.at(RIGHT), &[]);
    assert_eq!(yard.selected(), [RIGHT]);
    yard.undo();
    yard.select(&[THIRD]);
    assert_eq!(linked(&yard), "None");
}

/// The gizmo's arrow up, and the place that is `up_m` above it.
fn grab_arrow_up(yard: &Yard, uuid: &str, up_m: f32) -> (Vec2, Vec2) {
    let start = yard.place_of(uuid);
    let grab_m = yard.view().meters_per_pixel_at(start) * 65.0;
    let above = |up_m| yard.pixels_of(start.translated(Vec3::Y * up_m));
    (above(grab_m), above(grab_m + up_m))
}

#[test]
fn a_gizmo_drag_is_one_undo_step_that_an_agent_cannot_cut_into() {
    let parent = json_object! {
        "Transform": json_object! {
            "position": Json::from(vec![0.0, 1.5, 0.0]),
            "rotation": Json::from(vec![20.0, 40.0, 10.0]),
            "scale": Json::from(vec![2.0, 2.0, 2.0]),
        },
    };
    let child = json_object! {
        "Transform": json_object! { "scale": Json::from(vec![0.2, 0.2, 0.2]) },
        "Mesh": mesh("engine://primitives/box"),
        "ChildOf": json_object! { "parent": LEFT },
    };
    let entities = [entity(LEFT, "parent", parent), entity(RIGHT, "box", child)];
    let mut yard = look_at(&scene(entities.into()));
    yard.select(&[RIGHT]);
    let start = yard.place_of(RIGHT);
    let (grab, raised) = grab_arrow_up(&yard, RIGHT, 0.32);
    let steps = yard.count_steps();

    yard.point(grab, true, true, &[]);
    assert_eq!(yard.selected(), [RIGHT]);
    yard.point((grab + raised) * 0.5, true, false, &[]);
    assert!(yard.place_of(RIGHT).y > start.y + 0.05);
    let patch = json_object! {
        "uuid": RIGHT,
        "components": json_object! { "Transform": place(0.0, 0.0, 0.0) },
    };
    let agent = EditSource::Agent("mcp".to_owned());
    assert!(
        yard.commands
            .invoke("entity_patch", &patch, &agent)
            .is_err()
    );
    yard.point(raised, true, false, &[]);
    let moved = yard.place_of(RIGHT);
    let wanted = start + DVec3::new(0.0, 0.32, 0.0);
    assert!(distance(moved, wanted) < 0.005, "{moved:?}");
    // Control snaps while snapping is off: 0.32 m to the step of 0.1 m.
    yard.point(raised, true, false, &[KeyCode::LeftControl]);
    assert!((yard.place_of(RIGHT).y - start.y - 0.3).abs() < 0.001);
    yard.point(raised, false, true, &[]);
    yard.step(1);

    assert_eq!(yard.count_steps(), steps + 1);
    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    assert!(distance(yard.place_of(RIGHT), start) < 1.0e-6);
}

#[test]
fn escape_and_undo_take_a_gizmo_drag_back() {
    for (moves_first, escapes) in [(false, false), (true, false), (true, true)] {
        let mut yard = two_boxes();
        yard.run(
            "entity_patch",
            json_object! { "uuid": LEFT, "name": "crate" },
        );
        yard.select(&[LEFT]);
        let start = yard.place_of(LEFT);
        let (grab, raised) = grab_arrow_up(&yard, LEFT, 0.5);
        yard.point(grab, true, true, &[]);
        if moves_first {
            yard.point(raised, true, false, &[]);
            assert_ne!(yard.place_of(LEFT), start);
        }
        let (key, held): (_, &[_]) = if escapes {
            (KeyCode::Escape, &[KeyCode::MouseLeft])
        } else {
            (KeyCode::KeyZ, &[KeyCode::MouseLeft, KeyCode::LeftControl])
        };
        yard.mouse(raised, held, Some(key), Vec2::ZERO, 0.0);
        let farther = raised - Vec2::new(0.0, 40.0);
        yard.point(farther, true, false, &[]);
        yard.point(farther, false, true, &[]);
        assert_eq!(yard.place_of(LEFT), start);
        assert_eq!(yard.name_of(LEFT), "crate");
        assert_eq!(yard.count_steps(), 1);
    }
}

#[test]
fn escape_takes_the_drag_back_and_not_what_an_agent_did_during_it() {
    let mut yard = two_boxes();
    yard.select(&[LEFT]);
    let start = yard.place_of(LEFT);
    let (grab, raised) = grab_arrow_up(&yard, LEFT, 0.5);
    yard.point(grab, true, true, &[]);
    yard.point(raised, true, false, &[]);
    let renamed = json_object! { "uuid": RIGHT, "name": "crate" };
    let agent = EditSource::agent("chat");
    (yard.commands.invoke("entity_patch", &renamed, &agent)).unwrap();
    yard.mouse(
        raised,
        &[KeyCode::MouseLeft],
        Some(KeyCode::Escape),
        Vec2::ZERO,
        0.0,
    );
    yard.point(raised, false, true, &[]);
    assert_eq!(yard.place_of(LEFT), start);
    assert_eq!(yard.name_of(RIGHT), "crate");
    assert_eq!(yard.count_steps(), 1);
}

#[test]
fn keys_and_toolbar_buttons_change_what_a_gizmo_drag_does() {
    let mut yard = two_boxes();
    yard.select(&[LEFT]);
    let start = yard.place_of(LEFT);
    let center = yard.at(LEFT);
    let aside = center + Vec2::new(40.0, -40.0);
    yard.press(KeyCode::KeyR, &[]);
    yard.drag_with(center, aside, &[]);
    let scale = yard.scale_of(LEFT).x;
    assert!(scale > 1.2);
    assert_eq!(yard.place_of(LEFT), start);

    // While the right button flies the camera, W is not the move key.
    yard.press(KeyCode::KeyW, &[KeyCode::MouseRight]);
    let center = yard.at(LEFT);
    yard.drag_with(center, center + Vec2::new(40.0, -40.0), &[]);
    assert!(yard.scale_of(LEFT).x > scale * 1.2);

    yard.click("toolbar_move");
    let center = yard.at(LEFT);
    yard.drag_with(center, center + Vec2::new(40.0, -40.0), &[]);
    assert_ne!(yard.place_of(LEFT), start);
}

#[test]
fn several_selected_entities_move_together() {
    let child = json_object! {
        "Transform": Json::object(),
        "ChildOf": json_object! { "parent": RIGHT },
    };
    let entities = [
        box_at(LEFT, "left", place(-1.5, 1.5, 0.0)),
        box_at(RIGHT, "right", place(1.5, 1.5, 0.0)),
        entity(THIRD, "child", child),
    ];
    let mut yard = look_at(&scene(entities.into()));
    // The child goes with its parent, and must not be moved twice.
    yard.select(&[LEFT, THIRD, RIGHT]);
    let (left, right) = (yard.place_of(LEFT), yard.place_of(RIGHT));
    let steps = yard.count_steps();
    let (grab, raised) = grab_arrow_up(&yard, RIGHT, 0.5);
    yard.drag_with(grab, raised, &[]);
    let up = DVec3::new(0.0, 0.5, 0.0);
    assert!(distance(yard.place_of(LEFT), left + up) < 0.01);
    assert!(distance(yard.place_of(RIGHT), right + up) < 0.01);
    assert!(distance(yard.place_of(THIRD), yard.place_of(RIGHT)) < 0.001);
    assert_eq!(yard.count_steps(), steps + 1);
    yard.undo();
    yard.step(1);
    assert!(distance(yard.place_of(LEFT), left) < 0.001);
    assert!(distance(yard.place_of(RIGHT), right) < 0.001);
}

#[test]
fn several_entities_turn_around_the_gizmo_and_grow_away_from_it() {
    let mut yard = two_boxes();
    yard.select(&[RIGHT, LEFT]);
    let (left, right) = (yard.place_of(LEFT), yard.place_of(RIGHT));
    yard.press(KeyCode::KeyE, &[]);
    // The ring around Y, off the point where another ring crosses it.
    let on_ring = Vec3::new(0.4, 0.0, 1.0).normalize();
    let radius_m = yard.view().meters_per_pixel_at(left) * 90.0;
    let grab = yard.pixels_of(left.translated(on_ring * radius_m));
    yard.drag_with(grab, grab + Vec2::new(30.0, 0.0), &[]);
    let turn = |yard: &Yard, uuid| {
        let pose = yard.world().get::<GlobalTransform>(yard.find(uuid));
        pose.unwrap().rotation
    };
    let turned = turn(&yard, LEFT);
    assert!(turned.dot(Quat::IDENTITY).abs() < 0.999);
    assert!(distance(yard.place_of(LEFT), left) < 0.001);
    let wanted = left + turned.as_dquat() * right.offset_from(left);
    assert!(distance(yard.place_of(RIGHT), wanted) < 0.002);

    yard.undo();
    yard.press(KeyCode::KeyR, &[]);
    let center = yard.at(LEFT);
    yard.drag_with(center, center + Vec2::new(40.0, -40.0), &[]);
    let growth = f64::from(yard.scale_of(LEFT).x);
    assert!(growth > 1.2);
    assert!((yard.place_of(RIGHT).x - left.x - 3.0 * growth).abs() < 0.001);
}

#[test]
fn dragging_the_gizmo_with_alt_moves_a_copy() {
    let mut yard = two_boxes();
    yard.select(&[LEFT]);
    let start = yard.place_of(LEFT);
    let (grab, raised) = grab_arrow_up(&yard, LEFT, 0.5);
    let alt = [KeyCode::LeftAlt];
    yard.point(grab, false, false, &alt);
    yard.drag_with(grab, raised, &alt);
    assert_eq!(yard.place_of(LEFT), start);
    let copy = yard.selected_one();
    assert_ne!(copy, LEFT);
    assert!(yard.place_of(&copy).y > start.y + 0.3);
}

#[test]
fn dragging_with_alt_leaves_a_part_that_cannot_be_copied_where_it_is() {
    let mut yard = Yard::new();
    let parts = yard.world().with_descendants(&[yard.find(FIRST_LAMP)]);
    let bulb = yard.world().entities().uuid(parts[1]).unwrap().to_string();
    let viewer = yard.commands.runtime_mut().viewer_camera_mut();
    viewer.stand_at(WorldPosition::new(2.0, 1.0, 5.0), Quat::IDENTITY);
    yard.step(2);
    yard.select(&[&bulb]);
    let start = yard.place_of(&bulb);
    let (grab, raised) = grab_arrow_up(&yard, &bulb, 0.4);
    let alt = [KeyCode::LeftAlt];
    yard.point(grab, false, false, &alt);
    yard.drag_with(grab, raised, &alt);
    assert_eq!(yard.place_of(&bulb), start, "{}", yard.status());

    // The same drag without Alt moves it, so the pointer was on the arrow.
    yard.point(grab, false, false, &[]);
    yard.drag_with(grab, raised, &[]);
    assert!(yard.place_of(&bulb).y > start.y + 0.2);
}

#[test]
fn the_mouse_moves_the_viewer_camera_over_the_view_only() {
    let mut yard = two_boxes();
    yard.select(&[LEFT]);
    let view = yard.middle_of("viewport_image");
    let outliner = yard.middle_of("outliner_rows");
    yard.mouse(outliner, &[], None, Vec2::ZERO, 1.0);
    yard.mouse(view, &[KeyCode::MouseRight], None, Vec2::ZERO, 1.0);
    assert_eq!(yard.viewer().position, EYE);
    yard.mouse(view, &[], None, Vec2::ZERO, -1.0);
    let zoomed = yard.viewer().position;
    assert!(zoomed.z > EYE.z + 0.5);

    // A pan that began on the view goes on outside it, one that began outside does nothing.
    let middle = KeyCode::MouseMiddle;
    let aside = Vec2::new(50.0, 0.0);
    yard.mouse(outliner, &[], Some(middle), Vec2::ZERO, 0.0);
    yard.mouse(view, &[middle], None, aside, 0.0);
    assert_eq!(yard.viewer().position, zoomed);
    yard.mouse(view, &[], None, Vec2::ZERO, 0.0);
    yard.mouse(view, &[], Some(middle), Vec2::ZERO, 0.0);
    yard.mouse(outliner, &[middle], None, aside, 0.0);
    assert!(yard.viewer().position.x > zoomed.x + 0.1);
    yard.mouse(view, &[], None, Vec2::ZERO, 0.0);

    // Alt and a drag on another entity, then beside the gizmo of the selected one: it only orbits.
    let pivot = yard.place_of(LEFT);
    let away_m = distance(yard.viewer().position, pivot);
    let alt = KeyCode::LeftAlt;
    for under in [RIGHT, LEFT] {
        let from = yard.viewer().position;
        let at = if under == LEFT {
            yard.beside(LEFT)
        } else {
            yard.at(RIGHT)
        };
        yard.mouse(at, &[alt], None, Vec2::ZERO, 0.0);
        yard.mouse(at, &[alt], Some(KeyCode::MouseLeft), Vec2::ZERO, 0.0);
        yard.mouse(
            at,
            &[alt, KeyCode::MouseLeft],
            None,
            Vec2::new(60.0, 0.0),
            0.0,
        );
        yard.mouse(at, &[], None, Vec2::ZERO, 0.0);
        let now = yard.viewer().position;
        assert!(distance(now, from) > 0.1, "{under} at {at:?}");
        assert!((distance(now, pivot) - away_m).abs() < 0.01);
    }
    assert_eq!(yard.selected(), [LEFT]);
    assert_eq!(yard.place_of(LEFT), pivot);
}

#[test]
fn the_view_is_the_viewers_until_play_and_again_after_stop() {
    let mut yard = Yard::new();
    assert!(yard.is_viewer_used());
    let state = |yard: &Yard| PlayState::of(yard.commands.runtime());
    yard.press(KeyCode::F8, &[]);
    assert_eq!(state(&yard), PlayState::Playing);
    assert!(!yard.is_viewer_used());
    yard.press(KeyCode::F8, &[KeyCode::LeftShift]);
    assert_eq!(state(&yard), PlayState::Paused);
    assert!(!yard.is_viewer_used());
    yard.press(KeyCode::Escape, &[KeyCode::LeftShift]);
    assert_eq!(state(&yard), PlayState::Editing);
    assert!(yard.is_viewer_used());
    yard.editor.stop(&mut yard.commands);
    assert!(!yard.commands.runtime().viewer_camera().enabled);
}

#[test]
fn f_looks_at_the_selected_entity_with_what_is_under_it() {
    let child = json_object! {
        "Transform": place(0.0, 0.0, 20.0),
        "Mesh": mesh("engine://primitives/box"),
        "ChildOf": json_object! { "parent": LEFT },
    };
    let group = json_object! { "Transform": place(10.0, 0.0, 0.0) };
    let entities = [entity(LEFT, "group", group), entity(RIGHT, "crate", child)];
    let mut yard = look_at(&scene(entities.into()));
    yard.select(&[LEFT]);
    yard.press(KeyCode::KeyF, &[]);
    let middle = yard.middle_of("viewport_image");
    assert!((yard.at(RIGHT) - middle).length() < 5.0);
    // Half the diagonal of the box fills the view, which is wider than high.
    let away_m = distance(yard.viewer().position, yard.place_of(RIGHT));
    assert!((1.0..3.0).contains(&away_m), "{away_m}");

    yard.press(KeyCode::F8, &[]);
    yard.press(KeyCode::F8, &[KeyCode::LeftShift]);
    yard.press(KeyCode::KeyF, &[]);
    assert!(yard.status().contains("Shift+Esc"), "{}", yard.status());
}

#[test]
fn a_selected_entity_without_a_mesh_is_marked() {
    let light = json_object! {
        "Transform": place(0.0, 2.0, 0.0),
        "PointLight": Json::object(),
        "ChildOf": json_object! { "parent": RIGHT },
    };
    let entities = [
        box_at(LEFT, "crate", place(10.0, 0.0, 0.0)),
        entity(
            RIGHT,
            "holder",
            json_object! { "Transform": place(-10.0, 0.0, 0.0) },
        ),
        entity(THIRD, "light", light),
    ];
    let mut yard = look_at(&scene(entities.into()));
    let near = |yard: &mut Yard, at: WorldPosition| {
        // A frame shows the lines and takes them away.
        let mut editor = yard.editor.borrow_mut();
        editor.act(&mut yard.commands, |cx, _| mark_undrawn_entities(cx));
        drop(editor);
        let lines = yard.world().service::<DebugDraw>().unwrap().lines();
        let is_near = |start: WorldPosition| start.distance_to(at) < 1.0;
        lines.iter().filter(|line| is_near(line.start)).count()
    };
    let (light_at, crate_at) = (yard.place_of(THIRD), yard.place_of(LEFT));
    assert_eq!(near(&mut yard, light_at), 0);
    yard.select(&[THIRD]);
    assert!(near(&mut yard, light_at) > 0);
    // The crate is outlined instead.
    yard.select(&[LEFT]);
    assert_eq!(near(&mut yard, crate_at), 0);
    assert_eq!(near(&mut yard, light_at), 0);
}

#[test]
fn end_puts_the_selection_on_the_floor() {
    let floor = json_object! {
        "Transform": json_object! {
            "position": Json::from(vec![0.0, 0.0, 0.0]),
            "scale": Json::from(vec![10.0, 1.0, 10.0]),
        },
        "Mesh": mesh("engine://primitives/box"),
    };
    let entities = [
        entity(LEFT, "floor", floor),
        box_at(RIGHT, "crate", place(0.0, 4.0, 0.0)),
        entity(
            THIRD,
            "above nothing",
            json_object! { "Transform": place(90.0, 4.0, 0.0) },
        ),
    ];
    let mut yard = look_at(&scene(entities.into()));
    yard.select(&[RIGHT]);
    yard.press(KeyCode::End, &[]);
    assert!((yard.place_of(RIGHT).y - 1.0).abs() < 0.001);
    yard.select(&[THIRD]);
    yard.press(KeyCode::End, &[]);
    assert!((yard.place_of(THIRD).y - 4.0).abs() < 0.001);
    assert!(yard.status().contains("nothing"), "{}", yard.status());
}

#[test]
fn a_view_along_an_axis_and_a_step_into_the_selected_entity() {
    let mut yard = two_boxes();
    yard.select(&[LEFT]);
    yard.run_by_name("view: from above");
    let looks = yard.viewer().rotation * Vec3::NEG_Z;
    assert!(looks.y < -0.999, "{}", yard.status());
    let middle = yard.middle_of("viewport_image");
    assert!((yard.at(LEFT) - middle).length() < 2.0);

    yard.run_by_name("view from the selected");
    assert_eq!(yard.viewer().position, yard.place_of(LEFT));
    let viewer = yard.commands.runtime_mut().viewer_camera_mut();
    let turned = Quat::from_axis_angle(Vec3::Y, 0.5);
    viewer.stand_at(EYE, turned);
    yard.step(1);
    yard.run_by_name("move the selected to this view");
    assert!(distance(yard.place_of(LEFT), EYE) < 0.001);
    let pose = yard
        .world()
        .get::<GlobalTransform>(yard.find(LEFT))
        .unwrap();
    assert!(pose.rotation.dot(turned).abs() > 0.99999);
}

#[test]
fn a_file_dropped_on_the_view_is_placed_where_the_pointer_is() {
    let mut yard = two_boxes();
    let drop_at = |yard: &mut Yard, at, path: &str| {
        yard.point(at, false, false, &[]);
        let mut editor = yard.editor.borrow_mut();
        editor.act(&mut yard.commands, |cx, panels| {
            cx.drop_on_viewport(panels, path);
        });
    };
    let count = yard.count_entities();
    let outliner = yard.middle_of("outliner_rows");
    drop_at(&mut yard, outliner, LAMP);
    let on_box = yard.at(LEFT);
    drop_at(&mut yard, on_box, RIGHT);
    assert_eq!(yard.count_entities(), count);

    // The box has no collider, and still the lamp lands on its near side.
    drop_at(&mut yard, on_box, LAMP);
    let lamp = yard.selected_one();
    assert!(
        yard.status().starts_with("Spawned lamp at"),
        "{}",
        yard.status()
    );
    let from_middle = yard.place_of(&lamp).offset_from(yard.place_of(LEFT)).abs();
    let farthest = from_middle.x.max(from_middle.y).max(from_middle.z);
    assert!((farthest - 0.5).abs() < 0.001, "{from_middle:?}");

    drop_at(&mut yard, on_box, "engine://models/crate.glb");
    let made = yard.selected_one();
    assert_eq!(yard.name_of(&made), "crate");
    assert!(yard.has::<Mesh>(&made));

    let count = yard.count_entities();
    drop_at(&mut yard, on_box, "game://sounds/bell.wav");
    assert_eq!(yard.count_entities(), count);
    assert!(
        yard.status().contains("field of Details"),
        "{}",
        yard.status()
    );
}

#[test]
fn every_row_of_the_create_menu_makes_its_entity() {
    let mut yard = look_at(&scene(Vec::new()));
    let names = [
        "Entity",
        "Cube",
        "Sphere",
        "Cylinder",
        "Cone",
        "Capsule",
        "Plane",
        "Ramp",
        "Point Light",
        "Spot Light",
        "Rect Light",
        "Directional Light",
        "Camera",
        "Player Start",
        "Environment",
    ];
    for (row, name) in names.into_iter().enumerate() {
        yard.click("menu_create");
        let popup = yard.node("menu_create_popup").min_pixels;
        // Below the border and the padding. Every row has room for a line above it.
        let top = 5.0 + 31.0 * row as f32 + 7.0 + 12.0;
        yard.click_at(popup + Vec2::new(40.0, top), &[]);
        yard.step(1);
        let made = yard.selected_one();
        assert_eq!(yard.name_of(&made), name);
        let has_mesh = (1..8).contains(&row);
        assert_eq!(yard.has::<Mesh>(&made), has_mesh, "{name}");
        assert_eq!(
            yard.has::<plana_physics::components::Collider>(&made),
            has_mesh
        );
    }
    let made = yard.count_entities();
    yard.click("toolbar_undo");
    assert_eq!(yard.count_entities(), made - 1);
    yard.click("toolbar_redo");
    assert_eq!(yard.count_entities(), made);
}

#[test]
fn what_is_created_has_a_name_of_its_own_and_a_useful_place() {
    let mut yard = look_at(&scene(Vec::new()));
    yard.run_by_name("create: cube");
    let first = yard.selected_one();
    assert_eq!(yard.name_of(&first), "Cube");
    assert!(
        yard.status().contains("Created 'Cube'"),
        "{}",
        yard.status()
    );
    // The view is level, so it stands on the ground ahead.
    let at = yard.place_of(&first);
    assert!(
        distance(at, WorldPosition::new(0.0, 0.5, -4.0)) < 0.001,
        "{at:?}"
    );
    yard.run_by_name("create: cube");
    let second = yard.selected_one();
    assert_ne!(yard.name_of(&second), "Cube");
    assert!(yard.name_of(&second).starts_with("Cube"));

    // A sun shines down, not along the ground.
    yard.run_by_name("create: directional light");
    let sun = yard.selected_one();
    assert!(yard.has::<DirectionalLight>(&sun));
    let pose = yard.world().get::<Transform>(yard.find(&sun)).unwrap();
    assert!((pose.rotation * Vec3::NEG_Z).y < -0.5);
    yard.run_by_name("create: directional light");
    assert!(yard.status().contains("a scene has one sun"));

    // A second sky would do nothing.
    yard.run_by_name("create: environment");
    let sky = yard.selected_one();
    assert!(yard.has::<Environment>(&sky));
    yard.select(&[]);
    yard.run_by_name("create: environment");
    assert_eq!(yard.selected(), [sky]);
}

#[test]
fn a_second_camera_stands_where_the_person_looks_from_and_does_not_take_the_view_of_the_game() {
    let eye = json_object! { "Transform": Json::object(), "Camera": Json::object() };
    let mut yard = look_at(&scene(vec![entity(LEFT, "eye", eye)]));
    yard.run_by_name("create: camera");
    let made = yard.selected_one();
    let camera = yard.world().get::<Camera>(yard.find(&made)).unwrap();
    assert!(!camera.is_active);
    assert!(yard.status().contains("still looks through 'eye'"));
    assert_eq!(yard.place_of(&made), EYE);
}

#[test]
fn picking_a_snap_step_turns_snapping_on() {
    let mut yard = two_boxes();
    yard.run_by_name("snap: move 50 cm");
    yard.select(&[LEFT]);
    let start = yard.place_of(LEFT);
    let (grab, raised) = grab_arrow_up(&yard, LEFT, 0.6);
    yard.drag_with(grab, raised, &[]);
    assert!(
        (yard.place_of(LEFT).y - start.y - 0.5).abs() < 0.001,
        "{}",
        yard.status()
    );
}

#[test]
fn keys_pick_how_the_view_is_drawn_without_an_undo_step() {
    let mut yard = Yard::new();
    let keys = [
        (KeyCode::Digit2, VisualizationMode::Wireframe),
        (KeyCode::Digit3, VisualizationMode::Unlit),
        (KeyCode::Digit5, VisualizationMode::DetailLighting),
        (KeyCode::Digit6, VisualizationMode::LightingOnly),
        (KeyCode::Digit7, VisualizationMode::LightComplexity),
        (KeyCode::Digit4, VisualizationMode::Lit),
    ];
    for (key, mode) in keys {
        yard.press(key, &[KeyCode::LeftAlt]);
        assert_eq!(yard.mode(), mode);
    }
    yard.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    assert_eq!(yard.mode(), VisualizationMode::Lit);

    // F3 goes through all of them and comes back to the first.
    let mut seen = Vec::new();
    loop {
        yard.press(KeyCode::F3, &[]);
        assert!(!seen.contains(&yard.mode()));
        seen.push(yard.mode());
        if yard.mode() == VisualizationMode::Lit {
            break;
        }
    }
    assert!(seen.len() > keys.len());
}

#[test]
fn f6_hides_the_debug_lines_but_not_the_guides_and_brings_the_same_back() {
    let mut yard = Yard::new();
    let shown = |yard: &Yard| yard.world().tuning::<DebugDrawParams>().clone();
    let has_guides = |yard: &Yard| shown(yard).player_starts && shown(yard).cameras;
    assert!(has_guides(&yard));
    yard.press(KeyCode::F6, &[]);
    assert!(shown(&yard).physics_colliders && shown(&yard).humanoid_skeleton);
    let patch = json_object! { "humanoid_skeleton": false, "locomotion": true };
    let runtime = yard.commands.runtime_mut();
    runtime.patch_tuning("debug_draw", &patch).unwrap();
    for is_shown in [false, true] {
        yard.press(KeyCode::F6, &[]);
        assert!(has_guides(&yard));
        assert_eq!(shown(&yard).physics_colliders, is_shown);
        assert_eq!(shown(&yard).locomotion, is_shown);
        assert!(!shown(&yard).humanoid_skeleton);
    }
}

#[test]
fn the_game_is_drawn_and_pointed_at_from_the_corner_of_the_view() {
    let mut yard = Yard::with_files(&[(YARD, &yard_scene())], |_| {});
    let image = yard.node("viewport_image");
    assert!(image.min_pixels.y > 0.0);
    let size = yard.commands.runtime().game_view_size();
    assert!((size - image.size_pixels).length() < 2.0);
    assert!(yard.file(LAMP).exists());
    yard.select(&[POST]);
    yard.press(KeyCode::Enter, &[KeyCode::LeftAlt]);
    assert_eq!(
        yard.commands.runtime().game_view_size(),
        Vec2::new(1280.0, 720.0)
    );
}

#[test]
fn keys_change_the_play_speed_step_by_step_until_its_ends() {
    let mut yard = Yard::new();
    let mut press_to_the_end = |key| {
        let mut speeds = vec![yard.commands.runtime().play_speed()];
        loop {
            yard.press(key, &[KeyCode::LeftControl]);
            let speed = yard.commands.runtime().play_speed();
            if speeds.last() == Some(&speed) {
                return speeds;
            }
            speeds.push(speed);
        }
    };
    let slower = press_to_the_end(KeyCode::Minus);
    assert!(slower[0] == 1.0 && slower.len() > 2);
    assert!(slower.is_sorted_by(|a, b| a > b) && slower.iter().all(|speed| *speed > 0.0));
    let faster = press_to_the_end(KeyCode::Equals);
    assert!(faster.is_sorted_by(|a, b| a < b) && faster.contains(&1.0));
    assert!(faster.last() > Some(&1.0));
}

fn uuids_named(yard: &Yard, name: &str) -> Vec<String> {
    let world = yard.world();
    let mut found = Vec::new();
    for entity in world.entities().all() {
        if world
            .get::<Name>(entity)
            .is_some_and(|own| own.name == name)
        {
            found.push(world.entities().uuid(entity).unwrap().to_string());
        }
    }
    found
}

#[test]
fn what_stands_around_an_open_prefab_is_no_part_of_it() {
    let mut yard = Yard::new();
    yard.open(LAMP);
    assert_eq!(uuids_named(&yard, "PreviewCamera").len(), 1);

    yard.run_by_name("create: camera");
    let made = yard.selected();
    assert_eq!(made.len(), 1);
    let camera = yard.world().get::<Camera>(yard.find(&made[0]));
    assert!(
        camera.expect("a camera was made").is_active,
        "{}",
        yard.status()
    );

    yard.run_by_name("create: environment");
    let made = yard.selected();
    assert_eq!(made.len(), 1, "{}", yard.status());
    let made = yard.find(&made[0]);
    assert!(yard.world().has::<Environment>(made));
    assert!(
        !yard.world().is_spawned_at_runtime(made),
        "{}",
        yard.status()
    );
}

#[test]
fn parts_of_an_open_prefab_that_a_box_or_select_all_picked_can_be_moved() {
    const LAMP_ROOT: &str = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31";
    const BULB: &str = "8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c";
    let mut yard = Yard::new();
    yard.open(LAMP);
    let viewer = yard.commands.runtime_mut().viewer_camera_mut();
    viewer.stand_at(WorldPosition::new(0.0, 0.5, 5.0), Quat::IDENTITY);
    yard.step(2);
    let below = yard.pixels_of(yard.place_of(LAMP_ROOT)) + Vec2::new(-60.0, 60.0);
    let above = yard.pixels_of(yard.place_of(BULB)) + Vec2::new(60.0, -60.0);
    yard.drag_with(below, above, &[]);
    assert_eq!(yard.selected(), [BULB]);
    let start = yard.place_of(BULB);
    let (grab, raised) = grab_arrow_up(&yard, BULB, 0.4);
    yard.drag_with(grab, raised, &[]);
    assert!(yard.place_of(BULB).y > start.y + 0.2, "{}", yard.status());
    yard.select(&[LAMP_ROOT]);
    assert_eq!(yard.selected(), [LAMP_ROOT]);
}
