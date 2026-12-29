//! Several machines that play one game, in one process and over a network that delays and loses packets.

use std::ops::{Deref, DerefMut};
use std::path::Path;

use plana_core::input::{GamepadAnalog, InputFrame, KeyCode, Keys};
use plana_core::math::{Vec2, WorldPosition};
use plana_core::person_id::PersonId;
use plana_core::uuid::Uuid;
use plana_gameplay::game::Game;
use plana_gameplay::multiplayer::{Multiplayer, MultiplayerState};
use plana_gameplay::player::Player;
use plana_net::line::LineConditions;
use plana_net::loopback::LoopbackNetwork;
use plana_net::transport::NetAddress;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::game_config;

/// The person at the machine that hosts.
pub const ANN: PersonId = PersonId(Uuid { high: 1, low: 1 });
/// The person at the machine that joins.
pub const BEN: PersonId = PersonId(Uuid { high: 2, low: 2 });

const FRAME_SEC: f64 = 1.0 / 60.0;

/// One machine with the person at it.
pub struct GameMachine {
    runtime: Runtime,
    /// Up is forward.
    pub stick: Vec2,
    pub key: Option<KeyCode>,
    keys: Keys,
}

impl Deref for GameMachine {
    type Target = Runtime;
    fn deref(&self) -> &Runtime {
        &self.runtime
    }
}
impl DerefMut for GameMachine {
    fn deref_mut(&mut self) -> &mut Runtime {
        &mut self.runtime
    }
}

impl GameMachine {
    pub fn new(game: Box<dyn Game>, person: PersonId, mut config: RuntimeConfig) -> Self {
        config.person = Some(person);
        Self {
            runtime: Runtime::new(config, Some(game)).expect("the game starts"),
            stick: Vec2::ZERO,
            key: None,
            keys: Keys::default(),
        }
    }

    pub fn frame(&mut self) {
        let down_before = self.keys.down;
        self.keys = Keys::default();
        if let Some(key) = self.key {
            self.keys.down.insert(key);
        }
        self.keys.add_changes_since(down_before);
        let gamepad = GamepadAnalog {
            left_stick: self.stick,
            ..GamepadAnalog::default()
        };
        self.runtime.platform().inject_input(InputFrame {
            gamepad: Some(gamepad),
            keys: self.keys,
            ..InputFrame::default()
        });
        self.runtime.step_frame().expect("a frame runs");
    }

    pub fn multiplayer(&self) -> Multiplayer {
        let shown = self.world.resource::<Multiplayer>();
        *shown.expect("the runtime shows it")
    }
    pub fn state(&self) -> MultiplayerState {
        self.multiplayer().state
    }

    pub fn player_of(&self, person: PersonId) -> Option<Player> {
        let players = self.world.query::<&Player>();
        let found = players.iter().find(|player| player.person == person);
        found.cloned()
    }
    pub fn find_character(&self, person: PersonId) -> Option<EntityId> {
        let player = self.player_of(person)?;
        self.world.entities().resolve(&player.controlled)
    }
    pub fn character_of(&self, person: PersonId) -> EntityId {
        self.find_character(person)
            .expect("the person has a character")
    }
    pub fn has_both_characters(&self) -> bool {
        self.find_character(ANN).is_some() && self.find_character(BEN).is_some()
    }
    pub fn place_of(&self, person: PersonId) -> WorldPosition {
        self.position(self.character_of(person))
    }
    pub fn place_named(&self, name: &str) -> WorldPosition {
        self.position(self.world.find_by_name(name).expect("the scene has it"))
    }
    fn position(&self, entity: EntityId) -> WorldPosition {
        self.world.expect::<Transform>(entity).position
    }
}

/// Ann hosts and Ben joins.
pub struct GameTable {
    network: LoopbackNetwork,
    host_address: NetAddress,
    pub host: GameMachine,
    pub guest: GameMachine,
}

impl GameTable {
    /// Both people walk in the first scene of a game of this repository.
    pub fn in_first_scene(game: fn() -> Box<dyn Game>, outputs: &Path) -> Self {
        let machine = |person, folder| {
            let game = game();
            let mut config = game_config(game.name(), &outputs.join(folder));
            if person == BEN {
                config.scene = None;
            }
            GameMachine::new(game, person, config)
        };
        let mut table = Self::new(machine(ANN, "host"), machine(BEN, "guest"));
        table.wait_for_both_characters();
        table.frames(30);
        table
    }

    pub fn new(mut host: GameMachine, guest: GameMachine) -> Self {
        let network = LoopbackNetwork::new(LineConditions {
            latency_sec: 0.03,
            jitter_sec: 0.01,
            loss_rate: 0.03,
            ..LineConditions::default()
        });
        let transport = network.make_transport();
        let host_address = transport.address();
        host.host_game_over(Box::new(transport), 4)
            .expect("Ann hosts");
        let mut table = Self {
            network,
            host_address,
            host,
            guest,
        };
        table.join();
        table
    }
    fn join(&mut self) {
        let transport = Box::new(self.network.make_transport());
        self.guest
            .join_game_over(transport, self.host_address)
            .expect("Ben joins");
    }

    pub fn frames(&mut self, count: u32) {
        for _ in 0..count {
            self.network.advance_time(FRAME_SEC);
            self.host.frame();
            self.guest.frame();
        }
    }
    /// Loses this part of all packets from now on.
    pub fn lose(&mut self, loss_rate: f32) {
        for machine in [&mut self.host, &mut self.guest] {
            machine.set_line_conditions(LineConditions {
                loss_rate,
                ..LineConditions::default()
            });
        }
    }
    /// Ben's machine is off: only the host runs.
    pub fn frames_of_host(&mut self, count: u32) {
        for _ in 0..count {
            self.network.advance_time(FRAME_SEC);
            self.host.frame();
        }
    }
    pub fn frames_until(&mut self, what: &str, reached: impl Fn(&Self) -> bool) {
        for _ in 0..600 {
            self.frames(1);
            if reached(self) {
                return;
            }
        }
        panic!("{what} does not happen");
    }
    pub fn wait_for_both_characters(&mut self) {
        self.frames_until("both characters are on both machines", |table| {
            table.host.has_both_characters() && table.guest.has_both_characters()
        });
    }

    /// Ben's program ends.
    pub fn end_guest(&mut self) {
        self.guest.leave_game();
    }
    /// Ben starts the program again on `guest` and joins.
    pub fn join_again(&mut self, guest: GameMachine) {
        self.guest = guest;
        self.join();
    }
}
