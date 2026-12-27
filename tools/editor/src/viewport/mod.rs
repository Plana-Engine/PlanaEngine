//! The 3D Viewport: where it is, who has its keys, and what the Editor draws over the picture of the game.

mod camera;
mod capture;
mod create;
mod drop;
mod moving;
mod pointer;
mod visualization;

use std::collections::HashSet;

use plana_core::math::{Vec3, Vec4};
use plana_core::string_id::StringId;
use plana_core::ui_draw::UiDrawList;
use plana_platform::input::{InputFrame, KeyCode};
use plana_runtime::runtime::GameViewArea;
use plana_ui::components::NodeArea;
use plana_world::components::{Camera, GlobalTransform, Mesh};
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, LineStyle};
use plana_world::entity::EntityId;
use plana_world::world::World;
use plana_world::world_systems::choose_active_camera;

use self::camera::CameraDrag;
use self::moving::EntityDrag;
use self::pointer::Press;
use crate::context::EditorContext;
use crate::gizmo::{GizmoHandle, GizmoMode, GizmoSettings};
use crate::panels::Panels;
use crate::play::PlayState;
use crate::shell_view::EditorShell;
use crate::shortcuts::ShortcutCommand;
use crate::viewport_view::ViewportView;

pub(crate) use self::camera::move_camera_by_mouse;
pub(crate) use self::create::list_create_rows;
pub(crate) use self::moving::{Snapping, list_snap_rows};
pub(crate) use self::pointer::update_viewport_pointer;
pub(crate) use self::visualization::{list_show_rows, list_visualization_rows};

#[derive(Default)]
pub struct Viewport {
    /// In display pixels. `None` while it does not show.
    area: Option<NodeArea>,
    pub gizmo: GizmoSettings,
    pub(crate) snapping: Snapping,
    hovered: Option<GizmoHandle>,
    drag: Option<EntityDrag>,
    press: Option<Press>,
    camera_drag: Option<CameraDrag>,
    /// The camera of a cutscene that the Timeline shows, instead of the viewer's.
    shows_sequence_camera: bool,
    /// Fields of `DebugDrawParams` that come back at the next press of the key.
    hidden_lines: Vec<&'static str>,
}

impl Viewport {
    /// A drag goes on with the handle it took.
    pub(crate) fn set_gizmo_mode(&mut self, mode: GizmoMode) {
        if self.drag.is_none() {
            self.gizmo.mode = mode;
        }
    }
}

impl EditorContext<'_> {
    /// The person looks around with a camera of their own.
    pub fn is_viewer_camera_used(&self) -> bool {
        let is_editing = self.play_state() == PlayState::Editing;
        is_editing && !self.viewport.shows_sequence_camera
            || self.runtime().find_open_effect().is_some()
    }

    /// `None` while nothing is drawn in the viewport.
    pub(crate) fn viewport_view(&self) -> Option<ViewportView> {
        let area = self.viewport.area?;
        let has_size = area.size_pixels.x > 0.0 && area.size_pixels.y > 0.0;
        has_size.then_some(ViewportView {
            camera: self.runtime().view_camera()?,
            min_pixels: area.min_pixels,
            size_pixels: area.size_pixels,
        })
    }

    /// The selected entities that the view marks.
    fn list_marked(&self) -> &[EntityId] {
        if self.viewport.shows_sequence_camera || self.game_has_input() {
            &[]
        } else {
            self.selection.all()
        }
    }
}

fn is_pointer_on_viewport(cx: &EditorContext, panels: &Panels) -> bool {
    cx.desk.is_immersive()
        || !cx.desk.was_menu_open
            && !cx.shell.is_menu_open()
            && !panels.dialog.is_open()
            && cx.shell.is_pointer_on("viewport_image")
            && !cx.is_pointer_on_window()
}

/// A click on the 3D Viewport gives it the keys, and a click elsewhere takes them away.
pub(crate) fn update_viewport_focus(cx: &mut EditorContext, panels: &Panels, input: &InputFrame) {
    let buttons = [
        KeyCode::MouseLeft,
        KeyCode::MouseRight,
        KeyCode::MouseMiddle,
    ];
    let is_clicked = buttons.iter().any(|button| input.was_key_pressed(*button));
    if is_clicked && is_pointer_on_viewport(cx, panels) {
        cx.finish_typing();
        cx.desk.viewport_has_focus = true;
        return;
    }
    let is_typing = cx.shell.typed_field().is_some();
    let window = cx.runtime_mut().platform();
    let is_clicked_elsewhere = is_clicked && !window.is_mouse_locked();
    if is_clicked_elsewhere || !window.has_window_focus() || is_typing {
        cx.desk.viewport_has_focus = false;
    }
}

/// After whatever may change who is looked through.
pub(crate) fn choose_view_camera(cx: &mut EditorContext, panels: &Panels) {
    cx.viewport.shows_sequence_camera =
        panels.timeline.follows_camera() && cx.is_sequence_camera_shown();
    let is_used = cx.is_viewer_camera_used();
    cx.runtime_mut().viewer_camera_mut().enabled = is_used;
}

/// After the layout, so that the game is drawn where the 3D Viewport is now.
pub(crate) fn place_viewport(cx: &mut EditorContext) {
    let image = if cx.desk.is_immersive() {
        "immersive_image"
    } else {
        "viewport_image"
    };
    let window = cx.shell.display_pixels();
    cx.viewport.area = cx.shell.find_node(image);
    let area = cx.viewport.area.map(|image| GameViewArea {
        min: image.min_pixels / window,
        size: image.size_pixels / window,
    });
    if area.is_none() {
        cx.desk.viewport_has_focus = false;
    }
    cx.runtime_mut().set_game_view_area(area);
}

/// The shell, and the gizmo and the selection box over it.
pub(crate) fn draw_tools(cx: &mut EditorContext, panels: &Panels) -> UiDrawList {
    let mut list = cx.shell.ui().draw_list().clone();
    if let Some(view) = cx.viewport_view() {
        cx.draw_gizmo(&mut list, &view, panels);
        cx.draw_selection_box(&mut list, &view);
    }
    list
}

pub(crate) fn outline_selected(cx: &mut EditorContext) {
    let outlined = cx.world().with_descendants(cx.list_marked());
    cx.runtime_mut().outline_entities(&outlined);
}

/// The entities that draw a mesh, and those above one.
fn find_outlined_trees(world: &World) -> HashSet<EntityId> {
    let mut outlined = HashSet::new();
    for (entity, _) in &world.query::<(EntityId, &Mesh)>() {
        let mut next = Some(entity);
        while let Some(entity) = next.filter(|entity| outlined.insert(*entity)) {
            next = world.parent_of(entity);
        }
    }
    outlined
}

/// A box and axes where a selected entity and what is under it draw no mesh to outline.
pub fn mark_undrawn_entities(cx: &mut EditorContext) {
    const HALF_SIZE_M: f32 = 0.35;
    const AXIS_LENGTH_M: f32 = 0.65;
    const ORANGE: Vec4 = Vec4::new(1.0, 0.58, 0.10, 0.95);
    let marked = cx.list_marked();
    if marked.is_empty() {
        return;
    }
    let world = cx.world();
    let outlined = find_outlined_trees(world);
    let draws_cameras = world.tuning::<DebugDrawParams>().cameras;
    let open_prefab = cx.runtime().find_open_prefab_root();
    let is_drawn = |entity| {
        outlined.contains(&entity)
            || (draws_cameras && world.has::<Camera>(entity))
            || open_prefab == Some(entity)
    };
    let undrawn = marked.iter().filter(|entity| !is_drawn(**entity));
    let places = undrawn.filter_map(|entity| world.get::<GlobalTransform>(*entity));
    let places: Vec<GlobalTransform> = places.cloned().collect();
    let Some(lines) = cx.runtime_mut().world.service_mut::<DebugDraw>() else {
        return;
    };
    let style = LineStyle::color(ORANGE).over_everything();
    for place in places {
        let half_size_m = Vec3::splat(HALF_SIZE_M);
        lines.wire_box(place.position, half_size_m, place.rotation, style);
        lines.world_axes(place.position, AXIS_LENGTH_M, style);
    }
}

pub(crate) fn update_viewport_hint(cx: &mut EditorContext) {
    let play = cx.play_state();
    let is_playing = play == PlayState::Playing;
    let has_focus = cx.desk.viewport_has_focus;
    let has_no_camera = is_playing && choose_active_camera(cx.world()).entity.is_none();
    let is_viewer_used = cx.is_viewer_camera_used();
    let picks_entity = cx.desk.waiting_link.is_some();
    let hint = if picks_entity {
        "editor.viewport.pick_entity"
    } else if has_no_camera {
        "editor.viewport.no_camera"
    } else if is_playing && !is_viewer_used {
        if has_focus {
            "editor.viewport.game_focused"
        } else {
            "editor.viewport.game"
        }
    } else if cx.viewport.shows_sequence_camera {
        "editor.viewport.sequence"
    } else if !is_viewer_used {
        "editor.viewport.paused"
    } else if has_focus {
        "editor.viewport.viewer_focused"
    } else {
        "editor.viewport.viewer"
    };
    let frame = match (play, has_focus) {
        (PlayState::Playing, _) => "editor_view_playing",
        (PlayState::Paused, _) => "editor_view_paused",
        (PlayState::Editing, true) => "editor_view_focused",
        (PlayState::Editing, false) => "editor_view_editing",
    };
    let help_keys = cx.describe_key(ShortcutCommand::ShowHelp);
    let release_keys = cx.describe_key(ShortcutCommand::ReleaseViewportFocus);
    let immersive_keys = cx.describe_key(ShortcutCommand::ToggleImmersive);
    let pause = cx
        .preferences
        .keys
        .find_chord_in_game(ShortcutCommand::TogglePause);
    let pause_keys = pause.map_or_else(
        || cx.text("editor.shortcut.no_key"),
        |chord| chord.to_string(),
    );
    let view = cx.shell.view::<EditorShell>();
    view.viewport_hint = StringId::new(hint);
    view.viewport_hint_style = StringId::new(if has_focus || picks_entity {
        "editor_body"
    } else {
        "editor_muted"
    });
    view.viewport_frame = StringId::new(frame);
    view.help_keys = help_keys;
    view.release_keys = release_keys;
    view.immersive_keys = immersive_keys;
    view.pause_keys = pause_keys;
}
