//! What a player does in the hotel.

use std::ops::{Deref, DerefMut};

use horror_sample::HorrorSample;
use horror_sample::chaser::{Chaser, ChaserState};
use horror_sample::doors::Door;
use horror_sample::flow::HorrorState;
use horror_sample::keys::{KeyPickup, KeyRing};
use plana_ai::behavior::{AiController, BehaviorRuntime};
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition, wrap_signed_rad, yaw_rad_of};
use plana_gameplay::camera_rig::FirstPersonCamera;
use plana_gameplay::game_state::GameState;
use plana_gameplay::interaction::{InteractionOptionItem, InteractorRuntime};
use plana_gameplay::player::Player;
use plana_platform::input::KeyCode;
use plana_playtest::{Held, Playtest};
use plana_runtime::config::RuntimeConfig;
use plana_ui::components::{ImageNode, NodeRuntime, TextRuntime};
use plana_world::Component;
use plana_world::components::{GlobalTransform, SequencePlayerRuntime};
use plana_world::entity::EntityId;

const RUN: Held = Held {
    stick: Vec2::ZERO,
    look_delta: Vec2::ZERO,
    keys: &[KeyCode::KeyW, KeyCode::LeftShift],
};
const WALK: Held = Held {
    keys: &[KeyCode::KeyW],
    ..RUN
};
const INTERACT: Held = Held {
    keys: &[KeyCode::KeyE],
    ..RUN
};
/// In front of the bar, where the office key lies.
pub const AT_KEY: (f64, f64) = (0.0, 0.4);
/// Out of sight of the chaser's marker.
pub const AT_START: WorldPosition = WorldPosition::new(0.0, 0.0, 8.5);

pub fn on_floor(x: f64, z: f64) -> WorldPosition {
    WorldPosition::new(x, 0.0, z)
}

pub struct Hotel(Playtest);

impl Deref for Hotel {
    type Target = Playtest;
    fn deref(&self) -> &Playtest {
        &self.0
    }
}
impl DerefMut for Hotel {
    fn deref_mut(&mut self) -> &mut Playtest {
        &mut self.0
    }
}

impl Hotel {
    pub fn at_title() -> Self {
        Self::with(|_| {})
    }
    pub fn with(change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        let mut play = Playtest::before_first_tick(Box::new(HorrorSample), change);
        play.ticks(1);
        Self(play)
    }
    pub fn in_round() -> Self {
        let mut hotel = Self::at_title();
        hotel.start_round();
        hotel
    }
    /// The player has the office key, and the chaser is there.
    pub fn with_chaser() -> Self {
        let mut hotel = Self::in_round();
        hotel.take_office_key();
        assert!(hotel.find("Chaser").is_some());
        hotel
    }

    pub fn start_round(&mut self) {
        self.tap_interact();
        self.ticks(1);
        assert!(self.is_in(HorrorState::Playing));
    }
    pub fn take_office_key(&mut self) {
        self.stand_and_aim_at(AT_KEY, "OfficeKeyItem");
        self.interact();
    }

    fn ui_node<T: Component>(&self, name: &str) -> &T {
        let ui = self.ui().world();
        ui.expect(ui.find_by_name(name).unwrap())
    }
    pub fn shown_text(&self, name: &str) -> &str {
        &self.ui_node::<TextRuntime>(name).string
    }
    pub fn shown_image(&self, name: &str) -> &str {
        &self.ui_node::<ImageNode>(name).image
    }
    pub fn is_ui_shown(&self, name: &str) -> bool {
        self.ui_node::<NodeRuntime>(name).shown
    }

    pub fn is_in(&self, state: HorrorState) -> bool {
        self.world.resource::<GameState>().unwrap().is_in(state)
    }
    pub fn character(&self) -> EntityId {
        let players = self.world.query::<&Player>();
        let controlled = players.first().unwrap().controlled;
        self.world.entities().resolve(&controlled).unwrap()
    }
    pub fn keys(&self) -> Vec<&'static str> {
        let ring = self.get::<KeyRing>(self.character());
        ring.keys.iter().map(|key| key.text()).collect()
    }
    pub fn key_on_the_floor(&self, key: &str) -> Option<EntityId> {
        let pickups = self.world.query::<(EntityId, &KeyPickup)>();
        let mut found = pickups
            .iter()
            .filter(|(_, pickup)| pickup.key.text() == key);
        found.next().map(|(entity, _)| entity)
    }
    pub fn door(&self, name: &str) -> &Door {
        self.get(self.named(name))
    }

    pub fn focus(&self) -> &InteractorRuntime {
        self.get(self.character())
    }
    /// The action that the interact key would start now.
    pub fn offered(&self) -> &InteractionOptionItem {
        self.focus().selected().expect("nothing in focus")
    }
    pub fn focused(&self) -> Option<EntityId> {
        self.world.entities().resolve(&self.focus().focused)
    }
    pub fn view(&self) -> &GlobalTransform {
        self.get(self.named("PlayerCamera"))
    }

    pub fn move_character(&mut self, position: WorldPosition) {
        let character = self.character();
        self.teleport(character, position, Quat::IDENTITY);
    }

    fn look_by(&mut self, right_deg: f32, down_deg: f32) {
        let rigs = self.world.query::<&FirstPersonCamera>();
        let deg_per_unit = rigs.first().unwrap().look_sensitivity_deg_per_unit;
        let look_delta = Vec2::new(right_deg / deg_per_unit, down_deg / deg_per_unit);
        self.hold(
            1,
            Held {
                look_delta,
                ..Held::NOTHING
            },
        );
    }
    pub fn look_toward(&mut self, direction: Vec3) {
        let (now, wanted) = (self.view().forward(), direction.normalize());
        let turn_rad = wrap_signed_rad(yaw_rad_of(wanted) - yaw_rad_of(now));
        let down_rad = (-wanted.y).asin() - (-now.y).asin();
        self.look_by(-turn_rad.to_degrees(), down_rad.to_degrees());
    }
    pub fn look_at(&mut self, place: WorldPosition) {
        let eye = self.view().position;
        self.look_toward(place.offset_from(eye).as_vec3());
    }

    pub fn walk(&mut self, ticks: u64) {
        self.hold(ticks, WALK);
    }
    pub fn run(&mut self, ticks: u64) {
        self.hold(ticks, RUN);
    }
    /// False when the round ends on the way.
    pub fn tries_to_run_to(&mut self, x: f64, z: f64) -> bool {
        for _ in 0..200 {
            if !self.is_in(HorrorState::Playing) {
                return false;
            }
            let at = self.position(self.character());
            let way = Vec3::new((x - at.x) as f32, 0.0, (z - at.z) as f32);
            let distance_m = way.length();
            if distance_m < 0.3 {
                self.ticks(10);
                return true;
            }
            self.look_toward(way);
            let ticks = (distance_m / 4.5 * 60.0) as u64;
            self.run(ticks.clamp(1, 8));
        }
        false
    }
    pub fn run_to(&mut self, x: f64, z: f64) {
        let arrived = self.tries_to_run_to(x, z);
        let at = self.position(self.character());
        assert!(arrived, "to {x}, {z}, but stands at {at:?}");
    }

    pub fn tap_interact(&mut self) {
        self.hold(1, INTERACT);
    }
    /// Waits a second, and until the reveal of the chaser ends if that starts.
    pub fn interact(&mut self) {
        self.tap_interact();
        self.ticks(60);
        for _ in 0..10 {
            let sequences = self.world.query::<&SequencePlayerRuntime>();
            if sequences.iter().any(SequencePlayerRuntime::is_running) {
                self.ticks(60);
            }
        }
    }
    /// Looks from the floor up until the player could use it.
    pub fn stand_and_aim_at(&mut self, (x, z): (f64, f64), name: &str) {
        let target = self.named(name);
        self.move_character(on_floor(x, z));
        self.look_by(0.0, -200.0);
        self.ticks(1);
        for _ in 0..180 {
            if self.focused() == Some(target) {
                return;
            }
            self.look_by(0.0, 1.0);
        }
        panic!("'{name}' cannot be used from {x}, {z}");
    }
    pub fn aim_at(&mut self, target: EntityId, place: WorldPosition) {
        self.look_at(place);
        self.ticks(1);
        assert_eq!(self.focused(), Some(target), "at {place:?}");
    }
    pub fn use_at(&mut self, name: &str, x: f64, y: f64, z: f64) {
        let target = self.named(name);
        self.aim_at(target, WorldPosition::new(x, y, z));
        self.interact();
    }

    fn door_panel(&self, door: &str) -> WorldPosition {
        let place = self.get::<GlobalTransform>(self.named(door));
        let center = place.rotation * Vec3::new(0.5, 1.05, 0.0);
        place.position.translated(center)
    }
    pub fn open_door(&mut self, door: &str) {
        self.aim_at(self.named(door), self.door_panel(door));
        self.interact();
        assert!(self.door(door).open);
    }
    pub fn shut_door(&mut self, door: &str) {
        self.look_at(self.door_panel(door));
        self.tap_interact();
        assert!(!self.door(door).open);
    }

    pub fn chaser_count(&self) -> usize {
        self.world.query::<&Chaser>().iter().count()
    }
    pub fn chaser_place(&self) -> WorldPosition {
        self.position(self.named("Chaser"))
    }
    /// The entity that thinks for the chaser.
    pub fn chaser_mind(&self) -> EntityId {
        let body = self.find("Chaser");
        let minds = self.world.query::<(EntityId, &AiController)>();
        let entities = self.world.entities();
        let mut steering = minds
            .iter()
            .filter(|(_, mind)| entities.resolve(&mind.controlled) == body);
        steering.next().unwrap().0
    }
    pub fn chaser_state(&self) -> ChaserState {
        let behavior = self.get::<BehaviorRuntime>(self.chaser_mind());
        ChaserState::of(behavior.state)
    }
    /// Checks before each tick and after the last.
    pub fn until_chaser_is_in(&mut self, state: ChaserState, most_ticks: u64) {
        for _ in 0..most_ticks {
            if self.chaser_state() == state {
                return;
            }
            self.ticks(1);
        }
        assert_eq!(self.chaser_state(), state, "after {most_ticks} ticks");
    }
}
