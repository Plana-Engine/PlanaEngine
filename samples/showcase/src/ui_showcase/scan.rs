//! A heads-up display over the running game. Labels stay on the things they name (`UiWorldAnchor`), a frame locks onto
//! the thing nearest the middle of the view, the compass turns with the camera, and a hit shakes the whole screen.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition, safe_normalize};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::{percent, percent_number, pixels};
use plana_world::components::{Camera, Projection, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource, ViewModel};

use super::ui_pages::{UiPages, turn_page};
use crate::input_action::{InputAction, InputAxis};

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

/// UI showcase: what the scanner remembers
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct Scan {
    /// The kind of the thing it locked last
    #[field(transient, read_only)]
    pub locked: Option<StringId>,
    /// For how long it has been near the middle of the view
    #[field(transient, read_only)]
    pub lock_sec: f32,
    /// 0 to 1
    #[field(default = 1.0, transient, read_only)]
    pub shield: f32,
    #[field(transient, read_only)]
    pub hits: u32,
}

/// What the buttons of the scanner ask for.
#[derive(Clone, Debug, UiActions)]
pub enum ScanAction {
    TakeHit,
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

/// A target as the camera sees it.
struct SeenTarget<'a> {
    target: &'a ScanTarget,
    middle: WorldPosition,
    distance_m: f32,
    /// How far it is from the middle of the view
    off_deg: f32,
}

impl<'a> SeenTarget<'a> {
    fn new(target: &'a ScanTarget, place: &Transform, eye: &Transform) -> Self {
        let middle = place.position.translated(Vec3::Y * target.height_m);
        let offset = middle.offset_from(eye.position).as_vec3();
        let cosine = safe_normalize(offset, Vec3::NEG_Z).dot(eye.forward());
        Self {
            target,
            middle,
            distance_m: offset.length(),
            off_deg: Degrees::from(Radians(cosine.clamp(-1.0, 1.0).acos())).0,
        }
    }

    fn item(&self, lens: &Projection, locked: bool) -> ScanTargetItem {
        let half_fov = Radians::from(lens.fov_y_deg).0 * 0.5;
        let view_height_m = 2.0 * self.distance_m * half_fov.tan();
        let frame_pixels = if view_height_m > 0.0 {
            self.target.size_m / view_height_m * FRAME_HEIGHT_PIXELS
        } else {
            0.0
        };
        ScanTargetItem {
            name_key: format!("item.{}", self.target.kind),
            distance: format!("{:.2}", self.distance_m),
            position: self.middle,
            frame_size: pixels(frame_pixels.round()),
            frame_offset: pixels((frame_pixels * -0.5).round()),
            locked,
        }
    }
}

/// By kind, with the place in the list of the one that is near enough to the middle of the view to be locked.
fn see_targets<'a>(
    targets: impl Iterator<Item = (&'a ScanTarget, &'a Transform)>,
    view: &ScanView,
    eye: &Transform,
) -> (Vec<SeenTarget<'a>>, Option<usize>) {
    let seen = targets.map(|(target, place)| SeenTarget::new(target, place, eye));
    let mut seen: Vec<_> = seen.collect();
    seen.sort_by_key(|seen| seen.target.kind.text());
    let nearest = seen
        .iter()
        .enumerate()
        .min_by(|(_, a), (_, b)| a.off_deg.total_cmp(&b.off_deg))
        .filter(|(_, nearest)| nearest.off_deg <= view.lock_deg)
        .map(|(index, _)| index);
    (seen, nearest)
}

pub(super) fn update_scan(
    actions: Actions<ScanAction>,
    players: Players,
    inputs: Res<PlayerInputs>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    targets: Query<(EntityId, &ScanTarget)>,
    mut cameras: Query<(EntityId, &mut ScanView)>,
    mut places: Query<&mut Transform>,
    mut scan: ResMut<Scan>,
) {
    let Some((camera, view)) = cameras.first_mut() else {
        return;
    };
    let Some(mut place) = places.get_mut(camera).filter(|_| pages.shows("scan")) else {
        return;
    };
    let mut turn = 0.0;
    let mut hits = actions.iter().count() as u32;
    for (_, player) in players.iter() {
        let input = inputs.for_player(player);
        turn += input.axis_2d(InputAxis::Move).x;
        hits += u32::from(input.was_action_pressed(InputAction::TakeHit));
    }
    view.turn(turn, time.delta_sec);
    place.edit(|place| place.rotation = view.rotation());
    let eye = place.clone();

    let placed = targets.iter();
    let placed = placed.filter_map(|(entity, target)| Some((target, places.get(entity)?)));
    let (seen, nearest) = see_targets(placed, view, &eye);
    let nearest = nearest.map(|nearest| seen[nearest].target.kind);
    scan.lock_sec = if nearest.is_some() && nearest == scan.locked {
        (scan.lock_sec + time.delta_sec).min(view.lock_sec)
    } else {
        0.0
    };
    scan.locked = nearest.or(scan.locked);

    let damage = view.hit_damage * hits as f32;
    let repaired = scan.shield + view.repair_per_sec * time.delta_sec;
    scan.shield = (repaired - damage).clamp(0.0, 1.0);
    scan.hits += hits;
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

/// UI showcase: the things in view that can be scanned
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ScanTargetsViewModel {
    pub targets: Vec<ScanTargetItem>,
}

/// UI showcase: the thing in the middle and how far it is read
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ScanLockViewModel {
    pub locking: bool,
    /// The thing was in the middle long enough to be read
    pub known: bool,
    pub name_key: String,
    pub note_key: String,
    pub fill: String,
    pub percent: String,
}

/// UI showcase: where the camera looks
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct CompassViewModel {
    pub heading: String,
    pub tape_offset: Vec2,
}

/// UI showcase: the shield
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ShieldViewModel {
    pub fill: String,
    pub percent: String,
    pub low: bool,
    /// Goes up with every hit, to shake the screen
    pub hits: u32,
}

fn view_scan_targets(
    targets: Query<(&ScanTarget, &Transform)>,
    cameras: Query<(&ScanView, &Projection, &Transform)>,
) -> ScanTargetsViewModel {
    let Some((view, lens, eye)) = cameras.first() else {
        return ScanTargetsViewModel::default();
    };
    let (seen, nearest) = see_targets(targets.iter(), view, eye);
    let items = seen.iter().enumerate();
    let items = items.map(|(index, seen)| seen.item(lens, nearest == Some(index)));
    ScanTargetsViewModel {
        targets: items.collect(),
    }
}

fn view_scan_lock(
    targets: Query<(&ScanTarget, &Transform)>,
    cameras: Query<(&ScanView, &Transform)>,
    scan: Res<Scan>,
) -> ScanLockViewModel {
    let Some((view, eye)) = cameras.first() else {
        return ScanLockViewModel::default();
    };
    let (_, nearest) = see_targets(targets.iter(), view, eye);
    let locking = nearest.is_some();
    let read_part = if view.lock_sec > 0.0 {
        scan.lock_sec / view.lock_sec
    } else {
        1.0
    };
    let known = locking && read_part >= 1.0;
    let name_key = scan.locked.map(|kind| format!("item.{kind}"));
    let name_key = name_key.unwrap_or_default();
    ScanLockViewModel {
        locking,
        known,
        note_key: if known {
            format!("{name_key}.note")
        } else {
            "scan.reading".into()
        },
        name_key,
        fill: percent(read_part),
        percent: percent_number(read_part),
    }
}

fn view_compass(cameras: Query<&ScanView>) -> CompassViewModel {
    let Some(view) = cameras.first() else {
        return CompassViewModel::default();
    };
    CompassViewModel {
        heading: format!("{:03.0}", (360.0 - view.yaw.0) % 360.0),
        tape_offset: Vec2::new(view.yaw.0 * TAPE_PIXELS_PER_DEG, 0.0),
    }
}

fn view_shield(cameras: Query<&ScanView>, scan: Res<Scan>) -> ShieldViewModel {
    let Some(view) = cameras.first() else {
        return ShieldViewModel::default();
    };
    ShieldViewModel {
        fill: percent(scan.shield),
        percent: percent_number(scan.shield),
        low: scan.shield <= view.low_shield,
        hits: scan.hits,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ScanTarget>();
    types.component::<ScanView>();
    types.resource::<Scan>();
    types.ui_actions::<ScanAction>();
    types.view_model(view_scan_targets);
    types.view_model(view_scan_lock);
    types.view_model(view_compass);
    types.view_model(view_shield);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, update_scan)
        .after(turn_page)
        .after(step_camera_rigs);
}
