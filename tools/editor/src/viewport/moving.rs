//! Moves the selected entities: by the gizmo, down to the floor and to where the viewer camera stands.

use plana_core::angle::Degrees;
use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Quat, Vec2, Vec3, WorldPosition, pitch_yaw_roll_deg_of};
use plana_core::reflect::Reflect as _;
use plana_runtime::entity_bounds::measure_entities;
use plana_world::components::{BoneSocketRuntime, GlobalTransform, Transform};
use plana_world::entity::EntityId;
use plana_world::world::World;

use super::camera::center_of;
use crate::context::EditorContext;
use crate::fields::round_to;
use crate::gizmo::{GizmoDrag, GizmoHandle, GizmoMode, GizmoPose, GizmoSnap};
use crate::menus::MenuRow;
use crate::names::uuid_text;
use crate::viewport_view::{ViewportView, WorldRay};

const MOVE_STEPS_M: [f32; 8] = [0.01, 0.05, 0.1, 0.25, 0.5, 1.0, 5.0, 10.0];
const ROTATE_STEPS_DEG: [f32; 6] = [5.0, 10.0, 15.0, 30.0, 45.0, 90.0];
const SCALE_STEPS: [f32; 4] = [0.05, 0.1, 0.25, 0.5];

#[derive(Clone, Copy, Debug)]
pub(crate) struct Snapping {
    /// Control turns it round during a drag.
    pub is_on: bool,
    pub steps: GizmoSnap,
}

impl Default for Snapping {
    fn default() -> Self {
        Self {
            is_on: false,
            steps: GizmoSnap {
                move_m: 0.1,
                rotate: Degrees(15.0),
                scale: 0.1,
            },
        }
    }
}

impl Snapping {
    /// To the grid of the floor.
    pub(super) fn snap_place(&self, place: WorldPosition) -> WorldPosition {
        if !self.is_on {
            return place;
        }
        let step_m = f64::from(self.steps.move_m);
        let snap = |value: f64| (value / step_m).round() * step_m;
        WorldPosition::new(snap(place.x), place.y, snap(place.z))
    }
}

/// What a scene file holds is short enough to read, and exact to a tenth of a millimeter.
pub(super) fn round_for_saving(value: f64) -> f64 {
    round_to(value, 10_000.0)
}
pub(super) fn position_to_json(position: WorldPosition) -> Json {
    let WorldPosition { x, y, z } = position;
    [x, y, z].map(round_for_saving).as_slice().into()
}
pub(super) fn vector_to_json(vector: Vec3) -> Json {
    let DVec3 { x, y, z } = vector.as_dvec3();
    [x, y, z].map(round_for_saving).as_slice().into()
}

/// The spaces that an entity's Transform is written in, the outermost first: its parent's and its socket's on it.
#[derive(Default)]
struct ParentSpace(Vec<(Quat, Vec3)>);

impl ParentSpace {
    fn of(world: &World, entity: EntityId) -> Self {
        let parent = world.parent_of(entity);
        let Some(parent) = parent.and_then(|parent| world.get::<GlobalTransform>(parent)) else {
            return Self::default();
        };
        let mut spaces = vec![(parent.rotation, parent.scale)];
        let socket = world.get::<BoneSocketRuntime>(entity);
        if let Some(socket) = socket.filter(|socket| socket.found) {
            spaces.push((socket.rotation, socket.scale));
        }
        Self(spaces)
    }

    /// `None` in a space that is scaled flat.
    fn to_local(&self, offset_m: DVec3) -> Option<DVec3> {
        let turned_back = |offset_m: DVec3, (rotation, scale): &(Quat, Vec3)| {
            rotation.inverse().as_dquat() * offset_m / scale.as_dvec3()
        };
        let local = self.0.iter().fold(offset_m, turned_back);
        local.is_finite().then_some(local)
    }
}

/// A scale of 0 stays 0 however often it is multiplied, so there the growth counts from 1.
fn grow(scale: Vec3, growth: Vec3) -> Vec3 {
    let grow = |scale: f32, growth: f32| {
        if scale == 0.0 {
            growth - 1.0
        } else {
            scale * growth
        }
    };
    Vec3::new(
        grow(scale.x, growth.x),
        grow(scale.y, growth.y),
        grow(scale.z, growth.z),
    )
}

/// The entity's own position, as its file has it, once it moved by `offset_m` in the world.
fn move_position(world: &World, entity: EntityId, offset_m: DVec3) -> Option<Json> {
    let local = world.get::<Transform>(entity)?;
    let moved = ParentSpace::of(world, entity).to_local(offset_m)?;
    Some(position_to_json(local.position + moved))
}

/// An entity as it was when the drag began.
struct DraggedEntity {
    entity: EntityId,
    global: GlobalTransform,
    local: Transform,
    parent_space: ParentSpace,
    sent: Json,
}

impl DraggedEntity {
    fn new(world: &World, entity: EntityId) -> Option<Self> {
        Some(Self {
            entity,
            global: world.get::<GlobalTransform>(entity)?.clone(),
            local: world.get::<Transform>(entity)?.clone(),
            parent_space: ParentSpace::of(world, entity),
            sent: Json::Null,
        })
    }

    /// The fields of its Transform once the gizmo went from `pivot` to `pose`.
    fn follow(&self, mode: GizmoMode, pivot: &GizmoPose, pose: &GizmoPose) -> Option<Json> {
        let mut changed = Json::object();
        let from_pivot = self.global.position.offset_from(pivot.position);
        let moved_m = match mode {
            GizmoMode::Move => pose.position.offset_from(pivot.position),
            GizmoMode::Rotate => {
                let turn = (pose.rotation * pivot.rotation.inverse()).normalize();
                let parent = self.global.rotation * self.local.rotation.inverse();
                let rotation = (parent.inverse() * turn * self.global.rotation).normalize();
                let degrees = pitch_yaw_roll_deg_of(rotation);
                changed.set("rotation", vector_to_json(degrees));
                turn.as_dquat() * from_pivot - from_pivot
            }
            GizmoMode::Scale => {
                // The gizmo only multiplies, so its factor is the same in the parent's space.
                changed.set("scale", vector_to_json(grow(self.local.scale, pose.growth)));
                // The others move away from the gizmo as they grow, so what is built of them stays together.
                let along_axes = pivot.rotation.inverse().as_dquat() * from_pivot;
                pivot.rotation.as_dquat() * (along_axes * pose.growth.as_dvec3()) - from_pivot
            }
        };
        if moved_m != DVec3::ZERO || mode == GizmoMode::Move {
            let moved = self.parent_space.to_local(moved_m)?;
            changed.set("position", position_to_json(self.local.position + moved));
        }
        Some(changed)
    }
}

/// A drag of the gizmo, and what moves with it.
pub(super) struct EntityDrag {
    gizmo: GizmoDrag,
    mode: GizmoMode,
    /// Where the gizmo stood.
    pivot: GizmoPose,
    active: Option<EntityId>,
    entities: Vec<DraggedEntity>,
    /// The drag moves a copy, which is made as soon as the pointer moves.
    copies_first: bool,
}

impl EntityDrag {
    pub(super) fn handle(&self) -> GizmoHandle {
        self.gizmo.handle()
    }
}

impl EditorContext<'_> {
    fn list_dragged(&self) -> Vec<DraggedEntity> {
        let world = self.world();
        let topmost = self.selection.list_topmost(world).into_iter();
        topmost
            .filter_map(|entity| DraggedEntity::new(world, entity))
            .collect()
    }

    pub(super) fn begin_entity_drag(
        &mut self,
        gizmo: GizmoDrag,
        pivot: GizmoPose,
        copies_first: bool,
    ) {
        let entities = self.list_dragged();
        let held = entities.iter();
        let held = held.map(|dragged| uuid_text(self.world(), dragged.entity));
        self.begin_pointer_drag(held.collect());
        self.viewport.drag = Some(EntityDrag {
            gizmo,
            mode: self.viewport.gizmo.mode,
            pivot,
            active: self.selection.active(),
            entities,
            copies_first,
        });
    }
    pub(super) fn end_entity_drag(&mut self) {
        if self.viewport.drag.take().is_some() && self.drag.is_going() {
            self.end_pointer_drag();
        }
    }

    pub(super) fn drag_entities_to(
        &mut self,
        view: &ViewportView,
        pointer: Vec2,
        input: &InputFrame,
    ) {
        let Some(mut drag) = self.viewport.drag.take() else {
            return;
        };
        // The person took the drag back.
        if !self.drag.is_going() {
            return;
        }
        if self.selection.active() != drag.active {
            self.end_pointer_drag();
            return;
        }
        let is_turned_round =
            input.is_key_down(KeyCode::LeftControl) || input.is_key_down(KeyCode::RightControl);
        let snapping = self.viewport.snapping;
        let snap = if snapping.is_on == is_turned_round {
            GizmoSnap::default()
        } else {
            snapping.steps
        };
        if let Some(pose) = drag.gizmo.drag_to(view, pointer, snap) {
            if std::mem::take(&mut drag.copies_first) {
                if !self.duplicate_selected_entities() {
                    self.end_pointer_drag();
                    return;
                }
                drag.active = self.selection.active();
                drag.entities = self.list_dragged();
            }
            for dragged in &mut drag.entities {
                let changed = dragged.follow(drag.mode, &drag.pivot, &pose);
                let Some(changed) = changed.filter(|changed| *changed != dragged.sent) else {
                    continue;
                };
                if let Some(uuid) = self.world().entities().uuid(dragged.entity) {
                    self.edit_component(uuid, Transform::NAME, &changed);
                }
                dragged.sent = changed;
            }
        }
        self.viewport.drag = Some(drag);
    }

    /// Down onto the next surface under each selected entity.
    pub(crate) fn snap_selected_to_floor(&mut self) {
        let world = self.world();
        let topmost = self.selection.list_topmost(world);
        let snapped = self.as_one_step(|cx| {
            let snap = |entity: &EntityId| cx.snap_to_floor(*entity).is_some();
            topmost
                .iter()
                .map(snap)
                .filter(|is_snapped| *is_snapped)
                .count()
        });
        if snapped == 0 {
            self.say("editor.status.no_floor");
        }
    }
    fn snap_to_floor(&mut self, entity: EntityId) -> Option<()> {
        let world = self.world();
        let whole = world.with_descendants(&[entity]);
        let bounds = measure_entities(world, self.runtime().assets(), &whole)?;
        let ray = WorldRay {
            origin: WorldPosition {
                y: bounds.max.y,
                ..center_of(&bounds)
            },
            direction: Vec3::NEG_Y,
        };
        let surfaces = self.find_surfaces(&ray);
        let floor = surfaces.iter().find(|hit| !whole.contains(&hit.entity))?;
        let floor_y = bounds.max.y - f64::from(floor.distance_m);
        let drop_m = DVec3::new(0.0, floor_y - bounds.min.y, 0.0);
        let position = move_position(self.world(), entity, drop_m)?;
        let uuid = self.world().entities().uuid(entity)?;
        let changed = json_object! { "position": position };
        self.edit_component(uuid, Transform::NAME, &changed);
        Some(())
    }

    /// Details shows the pose of the active entity alone, so only it moves.
    pub(crate) fn move_selected_to_view(&mut self) {
        if let Some((entity, changed)) = self.describe_move_to_view()
            && let Some(uuid) = self.world().entities().uuid(entity)
        {
            self.edit_component(uuid, Transform::NAME, &changed);
        }
    }
    fn describe_move_to_view(&self) -> Option<(EntityId, Json)> {
        let view = self.runtime().viewer_camera().pose.as_ref()?;
        let world = self.world();
        let entity = self.selection.active()?;
        let local = world.get::<Transform>(entity)?;
        let global = world.get::<GlobalTransform>(entity)?;
        let offset_m = view.position.offset_from(global.position);
        let parent = global.rotation * local.rotation.inverse();
        let degrees = pitch_yaw_roll_deg_of(parent.inverse() * view.rotation);
        let changed = json_object! {
            "position": move_position(world, entity, offset_m)?,
            "rotation": vector_to_json(degrees),
        };
        Some((entity, changed))
    }
}

/// Picking a step turns snapping on.
pub(crate) fn list_snap_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let chosen = cx.viewport.snapping.steps;
    let mut rows = Vec::new();
    let mut add = |label, text: String, steps: GizmoSnap, is_first: bool| {
        let mut row = MenuRow::new(label, move |cx, _| {
            cx.viewport.snapping = Snapping { is_on: true, steps };
        })
        .about(text.clone(), text);
        row.item.checked = steps == chosen;
        row.item.group_start = is_first && !rows.is_empty();
        rows.push(row);
    };
    for (place, move_m) in MOVE_STEPS_M.into_iter().enumerate() {
        let text = if move_m < 1.0 {
            format!("{:.0} cm", move_m * 100.0)
        } else {
            format!("{move_m} m")
        };
        let steps = GizmoSnap { move_m, ..chosen };
        add("editor.item.snap_move", text, steps, place == 0);
    }
    for (place, degrees) in ROTATE_STEPS_DEG.into_iter().enumerate() {
        let rotate = Degrees(degrees);
        let steps = GizmoSnap { rotate, ..chosen };
        add(
            "editor.item.snap_rotate",
            format!("{degrees}°"),
            steps,
            place == 0,
        );
    }
    for (place, scale) in SCALE_STEPS.into_iter().enumerate() {
        let steps = GizmoSnap { scale, ..chosen };
        let text = format!("{:.0}%", scale * 100.0);
        add("editor.item.snap_scale", text, steps, place == 0);
    }
    rows
}
