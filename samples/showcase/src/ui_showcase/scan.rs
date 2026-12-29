//! A heads-up display over the running game. Labels stay on the things they name (`UiWorldAnchor`), a frame locks onto
//! the thing nearest the middle of the view, the compass turns with the camera, and a hit shakes the whole screen.
//! `scan_view` makes what the screen shows.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Quat, Vec3, WorldPosition, safe_normalize};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::components::{Camera, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Component, Reflect, Resource};

use super::ui_pages::{UiPages, turn_page};
use crate::input_action::InputAction;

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
    /// A thing is near enough to the middle of the view
    #[field(transient, read_only)]
    pub locking: bool,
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

impl ScanTarget {
    pub(super) fn middle(&self, place: &Transform) -> WorldPosition {
        place.position.translated(Vec3::Y * self.height_m)
    }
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

    /// The kind of the thing nearest the middle of the view, if it is near enough to be locked.
    fn find_locked<'a>(
        &self,
        eye: &Transform,
        targets: impl Iterator<Item = (&'a ScanTarget, &'a Transform)>,
    ) -> Option<StringId> {
        let angles = targets.map(|(target, place)| {
            let way = target.middle(place).offset_from(eye.position).as_vec3();
            let cosine = safe_normalize(way, Vec3::NEG_Z).dot(eye.forward());
            let angle = Radians(cosine.clamp(-1.0, 1.0).acos());
            (Degrees::from(angle).0, target.kind)
        });
        let nearest = angles.min_by(|(a, _), (b, _)| a.total_cmp(b));
        nearest
            .filter(|(angle_deg, _)| *angle_deg <= self.lock_deg)
            .map(|(_, kind)| kind)
    }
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
        turn += input.move_vector.x;
        hits += u32::from(input.was_action_pressed(InputAction::TakeHit));
    }
    view.turn(turn, time.delta_sec);
    place.edit(|place| place.rotation = view.rotation());
    let eye = place.clone();

    let placed = targets.iter();
    let placed = placed.filter_map(|(entity, target)| Some((target, places.get(entity)?)));
    let nearest = view.find_locked(&eye, placed);
    scan.lock_sec = if nearest.is_some() && nearest == scan.locked {
        (scan.lock_sec + time.delta_sec).min(view.lock_sec)
    } else {
        0.0
    };
    scan.locking = nearest.is_some();
    scan.locked = nearest.or(scan.locked);

    let damage = view.hit_damage * hits as f32;
    let repaired = scan.shield + view.repair_per_sec * time.delta_sec;
    scan.shield = (repaired - damage).clamp(0.0, 1.0);
    scan.hits += hits;
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ScanTarget>();
    types.component::<ScanView>();
    types.resource::<Scan>();
    types.ui_actions::<ScanAction>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, update_scan)
        .after(turn_page)
        .after(step_camera_rigs);
}
