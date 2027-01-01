//! Games stepped without a runtime: the fixed-tick stages of the gameplay systems, over a world in memory.

mod camera_rig;
mod debug_lines;
mod follow_lag;
mod game_grammar;
mod game_state;
mod hits;
mod input_names;
mod interaction;
mod kinematic_mover;
mod player_character_input;
mod player_spawn;
mod registration;
mod save_game;
mod ui_actions;
mod view_text;

use std::rc::Rc;
use std::sync::Arc;

use plana_anim::engine::AnimationEngine;
use plana_asset::asset_manager::AssetManager;
use plana_core::error::{Error, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::{FieldFilter, NamedEnum};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::DrawnCameraInput;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::Player;
use plana_gameplay::player::PlayerInputs;
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_physics::physics_world::PhysicsWorld;
use plana_world::components::Transform;
use plana_world::debug_draw::DebugDrawParams;
use plana_world::draw_pose::DrawnCamera;
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::{Stage, SystemStage};
use plana_world::time::{FixedTime, FrameTime, TimePause};
use plana_world::world::{TuningOwner, World};
use plana_world::world_systems::{ActiveCamera, add_world_systems};

fn id(text: &str) -> StringId {
    StringId::new(text)
}

struct NoFiles;
impl Files for NoFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        Err(Error::not_found(format!("no file: '{path}'")))
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("no test writes a file")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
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

/// Its players look around, and do nothing else.
struct LookingGame;
impl Game for LookingGame {
    fn name(&self) -> &'static str {
        "looking"
    }
    fn register_types(&self, _: &mut GameTypes) {}
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(SystemStage::Input, look_around);
    }
}
fn look_around(mut characters: PlayerCharacters) {
    for (_, mut character) in characters.iter_mut() {
        character.look_with(id("look"));
    }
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
        world.register_tuning::<DebugDrawParams>(TuningOwner::Engine);
        world.set_resource(FixedTime::default());
        world.set_resource(FrameTime::default());
        world.set_resource(PlayerInputs::default());
        world.set_resource(ActiveCamera::default());
        world.set_resource(DrawnCamera::default());
        world.set_resource(DrawnCameraInput::default());
        game.register_types(&mut GameTypes::new(&mut world));
        let mut systems = Scheduler::default();
        add_world_systems(&mut systems);
        let assets = Arc::new(AssetManager::new(Arc::new(NoFiles)));
        PhysicsWorld::new(Some(assets.clone())).add_to(&mut world, &mut systems);
        plana_anim::register_types(&mut world);
        world.set_service(AnimationEngine::new(assets, Rc::new(NoFiles)));
        plana_anim::add_systems(&mut systems);
        plana_gameplay::add_systems(&mut systems);
        // The debug lines of gameplay are drawn before it.
        systems
            .add(SystemStage::Extract, |_: &mut World| {})
            .named("render_extract.extract");
        game.add_systems(&mut GameSystems::new(&mut systems, &world, game.name()));
        systems.build()?;
        Ok(Self {
            world,
            systems,
            paused_by_tools: false,
        })
    }

    fn tick(&mut self) {
        self.world.update_active_camera();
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
        time.scene_started |= !time.is_paused();
        let scene_started = time.scene_started;
        let frame = self.world.resource_mut::<FrameTime>().unwrap();
        frame.scene_started = scene_started;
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

    fn place(&self, entity: EntityId) -> &Transform {
        self.world.expect(entity)
    }
    fn spawn_at(&mut self, name: &str, x: f64, y: f64, z: f64) -> EntityId {
        let entity = self.world.spawn(name);
        self.world.insert(entity, Transform::at(x, y, z));
        entity
    }
    fn edit_place(&mut self, entity: EntityId, change: impl FnOnce(&mut Transform)) {
        self.world
            .get_mut::<Transform>(entity)
            .unwrap()
            .edit(change);
    }
    fn patch(&mut self, entity: EntityId, components: &Json) -> Result<()> {
        self.world
            .patch_components_json(entity, components, FieldFilter::All)
    }
    /// The player in slot 1, who has no mouse, steers `character`.
    fn give_to_player(&mut self, character: EntityId) {
        let player = self.world.spawn("Player");
        let controlled = self.world.entities().make_ref(character);
        self.world.insert(
            player,
            Player {
                slot: Some(1),
                controlled: Some(controlled),
                ..Player::default()
            },
        );
    }
    /// One tick in which that player looks around.
    fn look(&mut self, x: f32, y: f32) {
        let mut inputs = PlayerInputs::default();
        inputs.slots[1].axes_2d.insert(id("look"), Vec2::new(x, y));
        self.world.set_resource(inputs);
        self.tick();
        self.world.set_resource(PlayerInputs::default());
    }

    fn state(&self) -> &GameState {
        self.world.resource().expect("the game has a state")
    }
}
