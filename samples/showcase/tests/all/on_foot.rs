//! What a player does in the levels that are played on foot.

use std::ops::{Deref, DerefMut};

use plana_ai::behavior::{AiController, BehaviorRuntime};
use plana_core::input::KeyCode;
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition, wrap_signed_rad, yaw_rad_of};
use plana_gameplay::camera_rig::FirstPersonCamera;
use plana_gameplay::game_state::GameState;
use plana_gameplay::interaction::{InteractionOptionItem, InteractorRuntime};
use plana_gameplay::player::Player;
use plana_playtest::{Held, Playtest};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::sounds::Audio;
use plana_ui::components::{NodeRuntime, TextRuntime};
use plana_world::components::{GlobalTransform, SequencePlayerRuntime};
use plana_world::entity::EntityId;
use plana_world::world::Resource;
use plana_world::{Component, ViewModel};
use showcase::Showcase;
use showcase::ai_showcase::chaser::{Chaser, ChaserState};
use showcase::interaction_showcase::doors::Door;
use showcase::interaction_showcase::keys::KeyRing;
use showcase::play::PlayState;

pub const SEC: u64 = 60;

const RUN: Held = Held {
    stick: Vec2::ZERO,
    look_delta: Vec2::ZERO,
    keys: &[KeyCode::KeyW, KeyCode::LeftShift],
};
const INTERACT: Held = Held {
    keys: &[KeyCode::KeyE],
    ..RUN
};

pub fn on_floor(x: f64, z: f64) -> WorldPosition {
    WorldPosition::new(x, 0.0, z)
}

pub struct OnFoot(Playtest);

impl Deref for OnFoot {
    type Target = Playtest;
    fn deref(&self) -> &Playtest {
        &self.0
    }
}
impl DerefMut for OnFoot {
    fn deref_mut(&mut self) -> &mut Playtest {
        &mut self.0
    }
}

impl OnFoot {
    pub fn start(level: &str) -> Self {
        Self::with(level, |_| {})
    }
    pub fn with(level: &str, change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        let mut play = Playtest::before_first_tick(Box::new(Showcase), |config| {
            config.scene = Some(format!("game://scenes/{level}.scene.json"));
            change(config);
        });
        play.ticks(2);
        let play = Self(play);
        assert!(play.is_in(PlayState::Playing));
        play
    }

    pub fn count<T: Component>(&self) -> usize {
        self.world.query::<&T>().iter().count()
    }
    pub fn shown<T: Resource>(&self) -> &T {
        self.world.resource().expect("the showcase registered it")
    }
    pub fn view<T: ViewModel>(&self) -> T {
        self.world.view().expect("the showcase registered it")
    }
    fn ui_node<T: Component>(&self, name: &str) -> &T {
        let ui = self.ui().world();
        ui.expect(ui.find_by_name(name).unwrap())
    }
    pub fn shown_text(&self, name: &str) -> &str {
        &self.ui_node::<TextRuntime>(name).string
    }
    pub fn is_ui_shown(&self, name: &str) -> bool {
        self.ui_node::<NodeRuntime>(name).shown
    }

    pub fn is_in(&self, state: PlayState) -> bool {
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

    pub fn move_character(&mut self, position: WorldPosition) {
        let character = self.character();
        self.teleport(character, position, Quat::IDENTITY);
    }
    pub fn look_toward(&mut self, direction: Vec3) {
        let rigs = self.world.query::<(&FirstPersonCamera, &GlobalTransform)>();
        let (rig, view) = rigs.first().unwrap();
        let (now, wanted) = (view.forward(), direction.normalize());
        let turn_rad = wrap_signed_rad(yaw_rad_of(wanted) - yaw_rad_of(now));
        let down_rad = (-wanted.y).asin() - (-now.y).asin();
        let turn_deg = Vec2::new(-turn_rad.to_degrees(), down_rad.to_degrees());
        let look_delta = turn_deg / rig.look_sensitivity_deg_per_unit;
        self.hold(
            1,
            Held {
                look_delta,
                ..Held::NOTHING
            },
        );
    }
    pub fn look_at(&mut self, place: WorldPosition) {
        let eye = self.position(self.named("PlayerCamera"));
        self.look_toward(place.offset_from(eye).as_vec3());
    }

    pub fn run(&mut self, ticks: u64) {
        self.hold(ticks, RUN);
    }
    pub fn tap_interact(&mut self) {
        self.hold(1, INTERACT);
    }
    /// Stands at x, z without having walked there, and aims at the place.
    #[track_caller]
    pub fn aim(&mut self, (x, z): (f64, f64), name: &str, place: WorldPosition) {
        self.move_character(on_floor(x, z));
        self.ticks(2);
        self.look_at(place);
        self.ticks(1);
        assert_eq!(self.focused(), self.find(name), "'{name}' from {x}, {z}");
    }
    /// Waits a second, and until a cutscene that starts has ended.
    #[track_caller]
    pub fn use_from(&mut self, from: (f64, f64), name: &str, place: WorldPosition) {
        self.aim(from, name, place);
        self.tap_interact();
        self.ticks(SEC);
        for _ in 0..10 {
            if self.is_cutscene_running() {
                self.ticks(SEC);
            }
        }
    }
    pub fn is_cutscene_running(&self) -> bool {
        let sequences = self.world.query::<&SequencePlayerRuntime>();
        sequences.iter().any(SequencePlayerRuntime::is_running)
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
    #[track_caller]
    pub fn until_chaser_is_in(&mut self, state: ChaserState, most_ticks: u64) {
        for _ in 0..most_ticks {
            if self.chaser_state() == state {
                return;
            }
            self.ticks(1);
        }
        assert_eq!(self.chaser_state(), state, "after {most_ticks} ticks");
    }
    pub fn stand_before_chaser(&mut self) {
        let chaser = self.get::<GlobalTransform>(self.named("Chaser"));
        let in_front = chaser.position.translated(chaser.forward());
        self.move_character(on_floor(in_front.x, in_front.z));
        self.ticks(2);
        assert!(self.is_in(PlayState::Caught));
        assert_eq!(self.count::<Chaser>(), 1);
    }

    /// The files that are heard. A sound can be open and paused, such as that of a cutscene before it plays.
    pub fn heard(&self) -> Vec<String> {
        let state = self.world.service::<Audio>().unwrap().engine.inspect();
        let streams = state["streams"].elements().iter();
        streams
            .filter(|stream| stream["playing"].as_bool() == Some(true))
            .map(|stream| stream["name"].as_str().unwrap().to_owned())
            .collect()
    }
}
