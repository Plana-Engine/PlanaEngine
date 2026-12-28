//! The mouse and the commands that move the viewer camera, as in Unreal's viewport. The runtime flies it while the
//! right button is held.

use plana_core::input::{InputFrame, KeyCode};
use plana_core::math::{Vec3, WorldPosition};
use plana_runtime::entity_bounds::{Bounds, measure_entities};
use plana_world::components::GlobalTransform;

use super::is_pointer_on_viewport;
use crate::context::EditorContext;
use crate::panels::Panels;
use crate::shortcuts::ShortcutCommand;

/// How a held button moves the camera.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) enum CameraDrag {
    Orbit(WorldPosition),
    Pan,
}

pub(super) fn is_alt_down(input: &InputFrame) -> bool {
    input.is_key_down(KeyCode::LeftAlt) || input.is_key_down(KeyCode::RightAlt)
}

pub(super) fn center_of(bounds: &Bounds) -> WorldPosition {
    WorldPosition::default() + bounds.center()
}

pub(crate) fn move_camera_by_mouse(cx: &mut EditorContext, panels: &Panels, input: &InputFrame) {
    if !cx.is_viewer_camera_used() {
        cx.viewport.camera_drag = None;
        return;
    }
    let is_held = match cx.viewport.camera_drag {
        Some(CameraDrag::Orbit(_)) => input.is_key_down(KeyCode::MouseLeft),
        Some(CameraDrag::Pan) => input.is_key_down(KeyCode::MouseMiddle),
        None => false,
    };
    if !is_held {
        cx.viewport.camera_drag = None;
    }
    let is_flying = input.is_key_down(KeyCode::MouseRight);
    let is_turned = input.scroll_delta != 0.0;
    if is_flying && is_turned && cx.desk.viewport_has_focus {
        let viewer = cx.runtime_mut().viewer_camera_mut();
        viewer.change_speed(input.scroll_delta);
    }
    if is_pointer_on_viewport(cx, panels) {
        let is_orbit_asked = input.was_key_pressed(KeyCode::MouseLeft)
            && is_alt_down(input)
            && !is_flying
            && cx.viewport.hovered.is_none();
        if is_orbit_asked {
            cx.viewport.camera_drag = cx
                .find_orbit_pivot()
                .map(|(pivot, _)| CameraDrag::Orbit(pivot));
        } else if input.was_key_pressed(KeyCode::MouseMiddle) && cx.viewport.camera_drag.is_none() {
            cx.viewport.camera_drag = Some(CameraDrag::Pan);
        }
        if is_turned && !is_flying {
            let viewer = cx.runtime_mut().viewer_camera_mut();
            viewer.zoom(input.scroll_delta);
        }
    }
    let height_pixels = cx.runtime().game_view_size().y;
    let drag = cx.viewport.camera_drag;
    let viewer = cx.runtime_mut().viewer_camera_mut();
    match drag {
        Some(CameraDrag::Orbit(pivot)) => viewer.orbit(pivot, input.look_delta),
        Some(CameraDrag::Pan) => viewer.pan(input.look_delta, height_pixels),
        None => {}
    }
}

impl EditorContext<'_> {
    fn measure_selected(&self) -> Option<Bounds> {
        let world = self.world();
        let whole = world.with_descendants(&self.selection.list_topmost(world));
        measure_entities(world, self.runtime().assets(), &whole)
    }

    /// The middle of what is selected and its radius, or the place in the middle of the view.
    fn find_orbit_pivot(&mut self) -> Option<(WorldPosition, f32)> {
        match self.measure_selected() {
            Some(selected) => Some((center_of(&selected), selected.radius_m() as f32)),
            None => Some((self.find_place_in_view_center()?, 0.0)),
        }
    }

    pub(crate) fn focus_selected(&mut self) {
        if !self.runtime().viewer_camera().enabled {
            let stop = self.describe_key(ShortcutCommand::StopPlay);
            self.say_with("editor.status.focus_needs_viewer", [("stop", stop.into())]);
            return;
        }
        if self.require_selected().is_none() {
            return;
        }
        let Some(bounds) = self.measure_selected() else {
            self.say("editor.status.focus_no_position");
            return;
        };
        let view = self.runtime().game_view_size();
        let viewer = self.runtime_mut().viewer_camera_mut();
        let radius_m = bounds.radius_m() as f32;
        viewer.focus(center_of(&bounds), radius_m, view.x / view.y);
    }

    pub(crate) fn look_along(&mut self, direction: Vec3) {
        const AHEAD_M: f32 = 5.0;
        if !self.is_viewer_camera_used() {
            return;
        }
        let ahead = self.runtime().viewer_camera().pose.as_ref().map(|pose| {
            let forward = pose.rotation * Vec3::NEG_Z;
            (pose.position.translated(forward * AHEAD_M), 0.0)
        });
        if let Some((pivot, radius_m)) = self.find_orbit_pivot().or(ahead) {
            let viewer = self.runtime_mut().viewer_camera_mut();
            viewer.look_along(direction, pivot, radius_m);
        }
    }

    pub(crate) fn view_from_selected(&mut self) {
        let active = self.selection.active();
        let pose = active.and_then(|entity| self.world().get::<GlobalTransform>(entity));
        let Some((position, rotation)) = pose.map(|pose| (pose.position, pose.rotation)) else {
            return;
        };
        if self.is_viewer_camera_used() {
            let viewer = self.runtime_mut().viewer_camera_mut();
            viewer.stand_at(position, rotation);
        }
    }

    pub(crate) fn change_gizmo_axes(&mut self) {
        let gizmo = &mut self.viewport.gizmo;
        gizmo.local_axes = !gizmo.local_axes;
    }
}
