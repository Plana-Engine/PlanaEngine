//! The Create menu, and where in the view a new thing goes.

use plana_asset::builtin_primitives::{
    BOX_MESH_PATH, CAPSULE_MESH_PATH, CONE_MESH_PATH, CYLINDER_MESH_PATH, PLANE_MESH_PATH,
    RAMP_MESH_PATH, SPHERE_MESH_PATH, build_builtin_mesh,
};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Vec2, Vec3, WorldPosition, pitch_yaw_roll_deg_of};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::entity::EntityId;
use plana_world::world_systems::choose_active_camera_of;

use super::moving::{position_to_json, round_for_saving, vector_to_json};
use crate::context::EditorContext;
use crate::menus::{MenuRow, make_new_effect_row};
use crate::names::entity_label;
use crate::viewport_view::WorldRay;

/// Of what a scene uses only one of.
#[derive(Clone, Copy, PartialEq, Eq)]
enum SecondOne {
    /// The one there is gets selected instead.
    Refused,
    /// Made, and the status bar says with this string which one is in use.
    Unused(&'static str),
}

/// What the Create menu makes. Primitives come with their mesh and collider.
struct CreateKind {
    icon: &'static str,
    label: &'static str,
    name: &'static str,
    primitive: Option<&'static str>,
    component: Option<&'static str>,
    above_surface_m: f64,
    pitch_yaw_roll_deg: Vec3,
    second_one: Option<SecondOne>,
    starts_group: bool,
}

const PLAIN: CreateKind = CreateKind {
    icon: "",
    label: "",
    name: "",
    primitive: None,
    component: None,
    above_surface_m: 0.0,
    pitch_yaw_roll_deg: Vec3::ZERO,
    second_one: None,
    starts_group: false,
};

const LIGHT_HEIGHT_M: f64 = 2.0;
const DOWN: Vec3 = Vec3::new(-90.0, 0.0, 0.0);
const AFTERNOON: Vec3 = Vec3::new(-50.0, 30.0, 0.0);
const CAMERA: &str = "Camera";

static KINDS: [CreateKind; 15] = [
    CreateKind {
        icon: "editor.icon.entity",
        label: "editor.item.empty_entity",
        name: "Entity",
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.entity_mesh",
        label: "editor.item.cube",
        name: "Cube",
        primitive: Some(BOX_MESH_PATH),
        starts_group: true,
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.sphere",
        label: "editor.item.sphere",
        name: "Sphere",
        primitive: Some(SPHERE_MESH_PATH),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.cylinder",
        label: "editor.item.cylinder",
        name: "Cylinder",
        primitive: Some(CYLINDER_MESH_PATH),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.cone",
        label: "editor.item.cone",
        name: "Cone",
        primitive: Some(CONE_MESH_PATH),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.capsule",
        label: "editor.item.capsule",
        name: "Capsule",
        primitive: Some(CAPSULE_MESH_PATH),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.plane",
        label: "editor.item.plane",
        name: "Plane",
        primitive: Some(PLANE_MESH_PATH),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.ramp",
        label: "editor.item.ramp",
        name: "Ramp",
        primitive: Some(RAMP_MESH_PATH),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.entity_light",
        label: "editor.item.point_light",
        name: "Point Light",
        component: Some("PointLight"),
        above_surface_m: LIGHT_HEIGHT_M,
        starts_group: true,
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.spot_light",
        label: "editor.item.spot_light",
        name: "Spot Light",
        component: Some("SpotLight"),
        above_surface_m: LIGHT_HEIGHT_M,
        pitch_yaw_roll_deg: DOWN,
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.entity_light",
        label: "editor.item.rect_light",
        name: "Rect Light",
        component: Some("RectLight"),
        above_surface_m: LIGHT_HEIGHT_M,
        pitch_yaw_roll_deg: DOWN,
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.entity_sun",
        label: "editor.item.directional_light",
        name: "Directional Light",
        component: Some("DirectionalLight"),
        above_surface_m: LIGHT_HEIGHT_M,
        pitch_yaw_roll_deg: AFTERNOON,
        second_one: Some(SecondOne::Unused("editor.status.other_sun_used")),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.entity_camera",
        label: "editor.item.camera",
        name: "Camera",
        component: Some(CAMERA),
        second_one: Some(SecondOne::Unused("editor.status.other_camera_used")),
        starts_group: true,
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.entity_player_start",
        label: "editor.item.player_start",
        name: "Player Start",
        component: Some("PlayerStart"),
        ..PLAIN
    },
    CreateKind {
        icon: "editor.icon.entity_environment",
        label: "editor.item.environment",
        name: "Environment",
        component: Some("Environment"),
        second_one: Some(SecondOne::Refused),
        ..PLAIN
    },
];

impl CreateKind {
    /// It stands where the person looks from.
    fn is_camera(&self) -> bool {
        self.component == Some(CAMERA)
    }

    /// The one that the scene uses already.
    fn find_used(&self, cx: &EditorContext) -> Option<EntityId> {
        self.second_one?;
        let world = cx.world();
        if self.is_camera() {
            return choose_active_camera_of(world, |camera| !cx.is_of_preview_stage(camera)).entity;
        }
        let pool = world.pool_by_name(self.component?)?;
        let mut members = pool.members().iter();
        members.find(|&member| !cx.is_of_preview_stage(member))
    }

    /// How far a primitive reaches below its origin.
    fn depth_m(&self) -> f64 {
        let mesh = self.primitive.and_then(build_builtin_mesh);
        let heights = mesh.iter().flat_map(|mesh| &mesh.vertices);
        let lowest_m = heights.fold(0.0, |lowest: f32, vertex| lowest.min(vertex.position.y));
        f64::from(-lowest_m)
    }
}

pub(crate) fn list_create_rows(cx: &EditorContext) -> Vec<MenuRow> {
    let is_effect_open = cx.runtime().find_open_effect().is_some();
    let rows = KINDS.iter().map(|kind| {
        let mut row = MenuRow::new(kind.label, |cx, _| cx.create_entity(kind));
        row.item.icon = StringId::new(kind.icon);
        row.item.disabled = is_effect_open;
        row.item.group_start = kind.starts_group;
        row
    });
    rows.chain([make_new_effect_row()]).collect()
}

/// Where a ray that hits nothing meets the ground, else a little ahead.
fn find_ground_place(ray: &WorldRay) -> WorldPosition {
    const FARTHEST_GROUND_M: f64 = 100.0;
    const AHEAD_M: f64 = 10.0;
    const LEVEL_SLOPE: f64 = 0.1;
    let direction = ray.direction.as_dvec3();
    let distance_m = -ray.origin.y / direction.y;
    if distance_m > 0.0 && distance_m <= FARTHEST_GROUND_M {
        return ray.origin + direction * distance_m;
    }
    let mut ahead = ray.origin + direction * AHEAD_M;
    // A view that is nearly level would hold it at eye height, where a flat plane is only a line.
    if direction.y.abs() < LEVEL_SLOPE && ahead.y.abs() < AHEAD_M {
        ahead.y = 0.0;
    }
    ahead
}

impl EditorContext<'_> {
    pub(crate) fn find_place_in_view_center(&mut self) -> Option<WorldPosition> {
        let camera = self.runtime().view_camera()?;
        let ray = camera.view_ray(Vec2::ZERO);
        let ray = WorldRay {
            origin: camera.world_origin.translated(ray.origin_offset),
            direction: ray.direction,
        };
        Some(self.find_place_along(&ray))
    }
    pub(super) fn find_place_along(&mut self, ray: &WorldRay) -> WorldPosition {
        let surface = self.find_surfaces(ray).into_iter().next();
        surface.map_or_else(
            || find_ground_place(ray),
            |hit| ray.origin + ray.direction.as_dvec3() * f64::from(hit.distance_m),
        )
    }

    fn create_entity(&mut self, kind: &CreateKind) {
        let used = kind.find_used(self);
        let used_name = used.map(|used| entity_label(self.world(), used));
        if let Some((used, name)) = used.zip(used_name.clone())
            && kind.second_one == Some(SecondOne::Refused)
        {
            self.selection.set(used);
            self.say_with("editor.status.has_one", [("name", name.into())]);
            return;
        }

        let viewer = self.runtime().viewer_camera().pose.as_ref();
        let viewer = viewer.filter(|_| kind.is_camera());
        let (position, degrees) = if let Some(viewer) = viewer {
            (viewer.position, pitch_yaw_roll_deg_of(viewer.rotation))
        } else {
            let place = self.find_place_in_view_center().unwrap_or_default();
            let place = self.viewport.snapping.snap_place(place);
            let above_m = round_for_saving(kind.above_surface_m + kind.depth_m());
            let position = place + DVec3::new(0.0, above_m, 0.0);
            (position, kind.pitch_yaw_roll_deg)
        };
        let mut components = json_object! {
            "Transform": json_object! {
                "position": position_to_json(position),
                "rotation": vector_to_json(degrees),
            },
        };
        if let Some(component) = kind.component {
            let mut fields = Json::object();
            if kind.is_camera() && used.is_some() {
                fields.set("is_active", false);
            }
            components.set(component, fields);
        }
        let name = self.world().make_unique_name(kind.name);
        let mut params = json_object! { "name": name.as_str(), "components": components };
        if let Some(primitive) = kind.primitive {
            params.set("primitive", primitive);
        }
        let Ok(spawned) = self.invoke("entity_spawn", &params) else {
            return;
        };
        let uuid = spawned["uuid"].as_str().and_then(Uuid::parse);
        self.select_uuids(uuid.as_slice());
        self.say_with("editor.status.created", [("name", name.into())]);
        if let (Some(used), Some(SecondOne::Unused(note))) = (used_name, kind.second_one) {
            let note = self.text_with(note, [("name", used.into())]);
            self.add_status(&format!("; {note}"));
        }
    }
}
