//! Games stepped without a runtime: the fixed-tick stages of the gameplay systems, over a world in memory.

mod game_state;
mod kinematic_mover;
mod player_spawn;
mod registration;
mod save_game;
mod ui_actions;

use plana_core::error::Result;
use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::GameState;
use plana_world::scheduler::Scheduler;
use plana_world::system::{Stage, SystemStage};
use plana_world::time::{FixedTime, TimePause};
use plana_world::world::World;

fn id(text: &str) -> StringId {
    StringId::new(text)
}

/// Has no types and systems.
struct EmptyGame;
impl Game for EmptyGame {
    fn name(&self) -> &'static str {
        "empty"
    }
    fn register_types(&self, _: &mut GameTypes) {}
    fn add_systems(&self, _: &mut GameSystems) {}
}

struct Session {
    world: World,
    systems: Scheduler,
    paused_by_tools: bool,
}

impl Session {
    fn new(game: &dyn Game) -> Self {
        Self::try_new(game).expect("the systems of the game build")
    }

    fn try_new(game: &dyn Game) -> Result<Self> {
        let mut world = World::new(1);
        plana_gameplay::register_types(&mut world);
        world.set_resource(FixedTime::default());
        game.register_types(&mut GameTypes::new(&mut world));
        let mut systems = Scheduler::default();
        plana_gameplay::add_systems(&mut systems);
        game.add_systems(&mut GameSystems::new(&mut systems, &world, game.name()));
        systems.build()?;
        Ok(Self {
            world,
            systems,
            paused_by_tools: false,
        })
    }

    fn tick(&mut self) {
        let paused_by_game = self
            .world
            .resource::<GameState>()
            .is_some_and(GameState::is_paused);
        let time = self.world.resource_mut::<FixedTime>().unwrap();
        time.pause = match (self.paused_by_tools, paused_by_game) {
            (true, _) => TimePause::ByTools,
            (_, true) => TimePause::ByGame,
            _ => TimePause::None,
        };
        time.delta_sec = if time.is_paused() {
            0.0
        } else {
            time.step_sec as f32
        };
        if !self.paused_by_tools {
            self.world.clear_messages();
        }
        let ticked = SystemStage::ALL
            .iter()
            .map(|&(_, stage)| stage)
            .filter(|stage| stage.rules().on_fixed_tick);
        for stage in ticked {
            self.systems.run_stage(stage, &mut self.world).unwrap();
        }
        if !self.paused_by_tools {
            self.world.end_request_tick();
        }
    }

    fn ticks(&mut self, count: u32) {
        for _ in 0..count {
            self.tick();
        }
    }

    fn state(&self) -> &GameState {
        self.world.resource().expect("the game has a state")
    }
}
