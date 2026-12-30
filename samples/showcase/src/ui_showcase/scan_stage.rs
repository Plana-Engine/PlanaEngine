//! The stage of the scanner: the player turns the camera to look around.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{Quat, Vec3};
use plana_gameplay::camera_rig::step_camera_rigs;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_world::components::{Camera, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

use super::scan::{PAGE, update_scan};
use super::ui_pages::{UiPages, turn_page};
use crate::input_action::InputAxis;

/// UI showcase: a camera that the player turns to look around
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct ScanCamera {
    pub middle_yaw: Degrees,
    /// How far it turns to each side
    #[field(default = Degrees(30.0))]
    pub reach: Degrees,
    #[field(default = 30.0)]
    pub turn_deg_per_sec: f32,
    pub yaw: Degrees,
    pub pitch: Degrees,
}

impl ScanCamera {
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

pub(super) fn turn_scan_camera(
    players: Players,
    inputs: Res<PlayerInputs>,
    time: Res<FixedTime>,
    pages: Res<UiPages>,
    mut cameras: Query<(&mut ScanCamera, &mut Transform)>,
) {
    let Some((camera, mut place)) = cameras.first_mut().filter(|_| pages.shows(PAGE)) else {
        return;
    };
    let inputs = players.iter().map(|(_, player)| inputs.for_player(player));
    let turn: f32 = inputs.map(|input| input.axis_2d(InputAxis::Move).x).sum();
    camera.turn(turn, time.delta_sec);
    place.edit(|place| place.rotation = camera.rotation());
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ScanCamera>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, turn_scan_camera)
        .after(turn_page)
        .after(step_camera_rigs)
        .before(update_scan);
}
