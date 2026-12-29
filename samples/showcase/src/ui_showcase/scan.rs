//! A heads-up display over the running game. Labels stay on the things they name (`UiWorldAnchor`), a frame locks onto
//! the thing nearest the middle of the view, the compass turns with the camera, and a hit shakes the whole screen.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition, safe_normalize};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::UiActionMessage;
use plana_world::components::{Camera, Projection, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut};
use plana_world::{Component, Reflect, Resource};

use super::percent;
use super::ui_pages::{UiPages, turn_page};
use crate::input_action::InputAction;

const TAKE_HIT: &str = "ui_showcase.take_hit";
/// The compass tape in content/ui/ui_showcase/scan_hud.ui.json has this many pixels for each degree.
const TAPE_PIXELS_PER_DEG: f32 = 8.0;
const FRAME_HEIGHT_PIXELS: f32 = 1080.0;

/// UI showcase: a thing the scanner names
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct ScanTarget {
    /// Its text is the key item.<Kind>
    pub kind: StringId,
    /// Of its middle over its origin
    pub height_m: f32,
    /// How large the frame around it is
    #[field(default = 0.1)]
    pub size_m: f32,
}

/// UI showcase: a camera that looks around for the scanner
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct ScanView {
    pub middle_yaw: Degrees,
    /// How far it turns to each side
    #[field(default = Degrees(30.0))]
    pub reach: Degrees,
    #[field(default = 30.0)]
    pub turn_deg_per_sec: f32,
    pub yaw: Degrees,
    pub pitch: Degrees,
    /// How near the middle a thing must be to be locked
    #[field(default = 6.0)]
    pub lock_deg: f32,
    #[field(default = 1.0)]
    pub lock_sec: f32,
    /// Of a full shield
    #[field(default = 0.1)]
    pub hit_damage: f32,
    #[field(default = 0.05)]
    pub repair_per_sec: f32,
    #[field(default = 0.3)]
    pub low_shield: f32,
}

/// UI showcase: a thing the scanner names, as the screen shows it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ScanTargetItem {
    pub name_key: String,
    pub distance: String,
    pub position: WorldPosition,
    /// A Node length
    pub frame_size: String,
    /// Half of it, to the left and up
    pub frame_offset: String,
    pub locked: bool,
}

/// UI showcase: what the scanner shows
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct Scan {
    #[field(transient, read_only)]
    pub targets: Vec<ScanTargetItem>,
    #[field(transient, read_only)]
    pub lock_sec: f32,
    #[field(transient, read_only)]
    pub lock_key: String,
    #[field(transient, read_only)]
    pub note_key: String,
    #[field(transient, read_only)]
    pub lock_fill: String,
    #[field(transient, read_only)]
    pub lock_percent: String,
    #[field(transient, read_only)]
    pub locking: bool,
    #[field(transient, read_only)]
    pub known: bool,
    #[field(transient, read_only)]
    pub heading: String,
    #[field(transient, read_only)]
    pub tape_offset: Vec2,
    #[field(default = 1.0, transient, read_only)]
    pub shield: f32,
    #[field(transient, read_only)]
    pub shield_fill: String,
    #[field(transient, read_only)]
    pub shield_percent: String,
    #[field(transient, read_only)]
    pub shield_low: bool,
    #[field(transient, read_only)]
    pub hits: u32,
}

impl ScanView {
    fn turn(&mut self, turn: f32, delta_sec: f32) {
        let yaw = self.yaw.0 - turn * self.turn_deg_per_sec * delta_sec;
        let (middle, reach) = (self.middle_yaw.0, self.reach.0);
        self.yaw = Degrees(yaw.max(middle - reach).min(middle + reach));
    }

    fn rotation(&self) -> Quat {
        Quat::from_axis_angle(Vec3::Y, Radians::from(self.yaw).0)
            * Quat::from_axis_angle(Vec3::X, Radians::from(self.pitch).0)
    }
}

struct MeasuredTarget {
    item: ScanTargetItem,
    kind: StringId,
    /// How far it is from the middle of the view.
    off_deg: f32,
}

impl MeasuredTarget {
    fn new(target: &ScanTarget, place: &Transform, eye: &Transform, lens: &Projection) -> Self {
        let middle = place.position.translated(Vec3::Y * target.height_m);
        let offset = middle.offset_from(eye.position).as_vec3();
        let distance_m = offset.length();
        let cosine = safe_normalize(offset, Vec3::NEG_Z).dot(eye.forward());
        let half_fov = Radians::from(lens.fov_y_deg).0 * 0.5;
        let view_height_m = 2.0 * distance_m * half_fov.tan();
        let frame_pixels = if view_height_m > 0.0 {
            target.size_m / view_height_m * FRAME_HEIGHT_PIXELS
        } else {
            0.0
        };
        Self {
            item: ScanTargetItem {
                name_key: format!("item.{}", target.kind),
                distance: format!("{distance_m:.2}"),
                position: middle,
                frame_size: format!("{frame_pixels:.0}px"),
                frame_offset: format!("{:.0}px", frame_pixels * -0.5),
                locked: false,
            },
            kind: target.kind,
            off_deg: Degrees::from(Radians(cosine.clamp(-1.0, 1.0).acos())).0,
        }
    }
}

impl Scan {
    fn lock_nearest(&mut self, targets: &mut [MeasuredTarget], view: &ScanView, delta_sec: f32) {
        let nearest = targets
            .iter_mut()
            .min_by(|a, b| a.off_deg.total_cmp(&b.off_deg))
            .filter(|nearest| nearest.off_deg <= view.lock_deg);
        self.locking = nearest.is_some();
        self.lock_sec = match &nearest {
            Some(nearest) if nearest.item.name_key == self.lock_key => {
                (self.lock_sec + delta_sec).min(view.lock_sec)
            }
            _ => 0.0,
        };
        let part = if view.lock_sec > 0.0 {
            self.lock_sec / view.lock_sec
        } else {
            1.0
        };
        self.known = self.locking && part >= 1.0;
        self.lock_fill = percent(part);
        self.lock_percent = format!("{:.0}", 100.0 * part);
        self.note_key = "scan.reading".into();
        if let Some(nearest) = nearest {
            nearest.item.locked = true;
            self.lock_key.clone_from(&nearest.item.name_key);
            if self.known {
                self.note_key = format!("item.{}.note", nearest.kind);
            }
        }
    }

    fn show_shield(&mut self, view: &ScanView, hits: u32, delta_sec: f32) {
        let damage = view.hit_damage * hits as f32;
        self.shield = (self.shield + view.repair_per_sec * delta_sec - damage).clamp(0.0, 1.0);
        self.hits += hits;
        self.shield_fill = percent(self.shield);
        self.shield_percent = format!("{:.0}", 100.0 * self.shield);
        self.shield_low = self.shield <= view.low_shield;
    }
}

pub(super) fn update_scan(
    actions: Messages<UiActionMessage>,
    players: Players,
    inputs: Res<PlayerInputs>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    targets: Query<(EntityId, &ScanTarget)>,
    mut cameras: Query<(EntityId, &mut ScanView, &Projection)>,
    mut places: Query<&mut Transform>,
    mut scan: ResMut<Scan>,
) {
    let Some((camera, view, lens)) = cameras.first_mut() else {
        return;
    };
    let Some(mut place) = places.get_mut(camera).filter(|_| pages.shows("scan")) else {
        return;
    };
    let mut turn = 0.0;
    let hit = actions
        .iter()
        .filter(|message| message.action.text() == TAKE_HIT);
    let mut hits = hit.count() as u32;
    for (_, player) in players.iter() {
        let input = inputs.for_player(player);
        turn += input.move_vector.x;
        hits += u32::from(input.was_action_pressed(InputAction::TakeHit));
    }
    view.turn(turn, time.delta_sec);
    place.edit(|place| place.rotation = view.rotation());
    let eye = place.clone();

    let measured = targets.iter().filter_map(|(entity, target)| {
        let place = places.get(entity)?;
        Some(MeasuredTarget::new(target, place, &eye, lens))
    });
    let mut measured: Vec<_> = measured.collect();
    measured.sort_by_key(|target| target.kind.text());
    scan.lock_nearest(&mut measured, view, time.delta_sec);
    scan.targets = measured.into_iter().map(|target| target.item).collect();
    scan.show_shield(view, hits, time.delta_sec);
    scan.heading = format!("{:03.0}", (360.0 - view.yaw.0) % 360.0);
    scan.tape_offset = Vec2::new(view.yaw.0 * TAPE_PIXELS_PER_DEG, 0.0);
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ScanTarget>();
    types.component::<ScanView>();
    types.resource::<Scan>();
    types.ui_action(TAKE_HIT);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, update_scan)
        .after(turn_page)
        .after(step_camera_rigs);
}
