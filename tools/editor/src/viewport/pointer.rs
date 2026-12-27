//! What the left button does in the 3D Viewport: it takes a handle of the gizmo, selects what is under the pointer, or
//! draws a box around what to select.

use plana_core::math::Vec2;
use plana_core::ui_draw::UiDrawList;
use plana_platform::input::{InputFrame, KeyCode};
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::prefab::Prefab;

use super::camera::{CameraDrag, is_alt_down};
use super::is_pointer_on_viewport;
use crate::context::EditorContext;
use crate::gizmo::{GizmoDrag, GizmoPose, draw_gizmo, find_handle};
use crate::panels::Panels;
use crate::picking::{SurfaceHit, choose_clicked, entities_in_box, surfaces_along_ray};
use crate::play::PlayState;
use crate::selection::SelectionChange;
use crate::viewport_view::{ViewportView, WorldRay};

/// A press that moves less is a click.
const CLICK_SPREAD_PIXELS: f32 = 3.0;
const SLOWEST_DOUBLE_CLICK_SEC: f64 = 0.5;

/// The last press that selected something, which becomes a selection box when the pointer moves.
pub(super) struct Press {
    pointer: Vec2,
    at_sec: f64,
    /// What stays selected beside what is in the box.
    kept: Vec<EntityId>,
    is_held: bool,
    has_moved: bool,
}

/// The nearest one; pressed at the same place again, the one behind what is selected there.
fn choose_along_ray(
    hits: &[EntityId],
    selected: Option<EntityId>,
    is_same_place: bool,
) -> Option<EntityId> {
    let place = hits
        .iter()
        .position(|hit| is_same_place && Some(*hit) == selected);
    let behind = place.and_then(|place| hits.get(place + 1));
    behind.or(hits.first()).copied()
}

pub(crate) fn update_viewport_pointer(cx: &mut EditorContext, panels: &Panels, input: &InputFrame) {
    cx.viewport.hovered = None;
    let is_down = input.is_key_down(KeyCode::MouseLeft);
    let is_pressed = input.was_key_pressed(KeyCode::MouseLeft);
    let is_on_viewport = is_pointer_on_viewport(cx, panels);
    let picks_nothing = cx.desk.is_immersive() || cx.play_state() == PlayState::Playing;
    if picks_nothing || (is_pressed && !is_on_viewport) {
        cx.desk.waiting_link = None;
    }
    let pose = cx.find_gizmo_pose(panels);
    if !is_down || pose.is_none() {
        cx.end_entity_drag();
    }
    let Some((pointer, view)) = cx.shell.pointer().zip(cx.viewport_view()) else {
        return;
    };
    if let Some(press) = &mut cx.viewport.press {
        press.is_held &= is_down;
        if press.is_held {
            cx.select_in_box(&view, pointer);
            return;
        }
    }
    if cx.viewport.drag.is_some() {
        cx.drag_entities_to(&view, pointer, input);
        return;
    }
    let is_orbiting = matches!(cx.viewport.camera_drag, Some(CameraDrag::Orbit(_)));
    if picks_nothing || !is_on_viewport || input.is_key_down(KeyCode::MouseRight) || is_orbiting {
        return;
    }
    let gizmo = cx.viewport.gizmo;
    let hovered = pose
        .as_ref()
        .and_then(|pose| find_handle(&view, pose, gizmo, pointer));
    cx.viewport.hovered = hovered;
    if !is_pressed {
        return;
    }
    if let Some((pose, handle)) = pose.zip(hovered) {
        let drag = GizmoDrag::new(&view, pose, gizmo, handle, pointer);
        cx.begin_entity_drag(drag, pose, is_alt_down(input));
    } else {
        cx.select_at(&view, pointer, input);
    }
}

impl EditorContext<'_> {
    /// `None` while there is nothing to move.
    fn find_gizmo_pose(&self, panels: &Panels) -> Option<GizmoPose> {
        let is_covered = self.desk.is_immersive()
            || self.shell.is_menu_open()
            || panels.dialog.is_open()
            || self.desk.open_window.is_some()
            || self.desk.waiting_link.is_some();
        if is_covered
            || self.play_state() == PlayState::Playing
            || self.viewport.shows_sequence_camera
        {
            return None;
        }
        let active = self.selection.active()?;
        // The place of a prefab's root comes from each instance.
        if self.runtime().find_open_prefab_root() == Some(active) {
            return None;
        }
        let place = self.world().get::<GlobalTransform>(active)?;
        Some(GizmoPose {
            position: place.position,
            rotation: place.rotation,
            scale: place.scale,
            ..GizmoPose::default()
        })
    }

    /// Everything drawn along the ray, the nearest first.
    pub(super) fn find_surfaces(&mut self, ray: &WorldRay) -> Vec<SurfaceHit> {
        match self.runtime_mut().picture_scene() {
            Ok(scene) => surfaces_along_ray(&scene, self.runtime().assets(), ray),
            Err(error) => {
                self.show_error(error.message);
                Vec::new()
            }
        }
    }

    /// The entities drawn under the pointer, the nearest first.
    fn find_clickable(&mut self, view: &ViewportView, pointer: Vec2) -> Vec<EntityId> {
        let surfaces = self.find_surfaces(&view.ray_through(pointer));
        let runtime = self.runtime();
        // The floor and the lights that a prefab or an effect is shown with belong to no file.
        let has_stage =
            runtime.find_open_prefab_root().is_some() || runtime.find_open_effect().is_some();
        let world = self.world();
        let mut hits: Vec<EntityId> = Vec::new();
        for SurfaceHit { entity, .. } in surfaces {
            let is_of_stage = has_stage && world.is_spawned_at_runtime(entity);
            if !is_of_stage && !hits.contains(&entity) {
                hits.push(entity);
            }
        }
        hits
    }

    fn link_to(&mut self, hit: Option<EntityId>) {
        let target = hit.map(|hit| choose_clicked(self.world(), hit, None));
        let target = target.and_then(|target| self.world().entities().uuid(target));
        if let Some((target, link)) = target.zip(self.desk.waiting_link.clone()) {
            self.desk.waiting_link = None;
            self.write_link(&link, Some(target));
        }
    }

    fn select_at(&mut self, view: &ViewportView, pointer: Vec2, input: &InputFrame) {
        let hits = self.find_clickable(view, pointer);
        if self.desk.waiting_link.is_some() {
            self.link_to(hits.first().copied());
            return;
        }

        let world = self.world();
        let change = SelectionChange::of_keys(input.keys.down);
        let is_replaced = change == SelectionChange::Replace;
        let now_sec = self.desk.now_sec;
        // A double click means one thing, not the one behind it.
        let is_same_place = is_replaced
            && self.viewport.press.as_ref().is_some_and(|last| {
                now_sec - last.at_sec > SLOWEST_DOUBLE_CLICK_SEC
                    && (last.pointer - pointer).length() < CLICK_SPREAD_PIXELS
            });
        let active = self.selection.active();
        let hit = choose_along_ray(&hits, active, is_same_place);
        // Ctrl and Shift pick whole instances until a part of one is picked.
        let picks_parts = is_replaced || !active.is_some_and(|active| world.has::<Prefab>(active));
        let clicked = hit.map(|hit| choose_clicked(world, hit, active.filter(|_| picks_parts)));
        let kept = if is_replaced {
            Vec::new()
        } else {
            self.selection.all().to_vec()
        };
        self.viewport.press = Some(Press {
            pointer,
            at_sec: now_sec,
            kept,
            is_held: true,
            has_moved: false,
        });
        match (change, clicked) {
            (SelectionChange::Replace, Some(clicked)) => self.selection.set(clicked),
            (SelectionChange::Replace, None) => self.selection.clear(),
            (SelectionChange::Toggle, Some(clicked)) => self.selection.toggle(clicked),
            (SelectionChange::Extend, Some(clicked)) => self.selection.add(clicked),
            (_, None) => {}
        }
    }

    fn select_in_box(&mut self, view: &ViewportView, pointer: Vec2) {
        let Some(press) = &mut self.viewport.press else {
            return;
        };
        press.has_moved |= (pointer - press.pointer).length() >= CLICK_SPREAD_PIXELS;
        if !press.has_moved {
            return;
        }
        let mut chosen = press.kept.clone();
        let corners = [press.pointer, pointer];
        for entity in entities_in_box(self.world(), view, corners) {
            if !chosen.contains(&entity) {
                chosen.push(entity);
            }
        }
        if chosen != self.selection.all() {
            self.selection.set_range(chosen);
        }
    }

    pub(super) fn draw_gizmo(&self, list: &mut UiDrawList, view: &ViewportView, panels: &Panels) {
        if let Some(pose) = self.find_gizmo_pose(panels) {
            let dragged = self
                .viewport
                .drag
                .as_ref()
                .map(super::moving::EntityDrag::handle);
            let lit = dragged.or(self.viewport.hovered);
            draw_gizmo(list, view, &pose, self.viewport.gizmo, lit);
        }
    }

    pub(super) fn draw_selection_box(&self, list: &mut UiDrawList, view: &ViewportView) {
        const EDGE_COLOR: u32 = 0xFFFF_FFFF;
        const FILL_COLOR: u32 = 0x20FF_FFFF;
        let press = self.viewport.press.as_ref();
        let Some(press) = press.filter(|press| press.is_held && press.has_moved) else {
            return;
        };
        let from = press.pointer;
        let to = self.shell.pointer().unwrap_or(from);
        let corners = [from, Vec2::new(to.x, from.y), to, Vec2::new(from.x, to.y)];
        view.paint(list, |painter| {
            painter.add_convex(&corners, FILL_COLOR);
            for (place, corner) in corners.iter().enumerate() {
                let next = corners[(place + 1) % corners.len()];
                painter.add_line(*corner, next, 1.0, EDGE_COLOR);
            }
        });
    }
}
