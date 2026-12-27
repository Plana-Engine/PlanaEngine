//! A hotel at night: find the keys and leave through the loading dock before the chaser finds you.

pub mod chaser;
pub mod checkpoints;
pub mod doors;
pub mod drawers;
pub mod flow;
pub mod hiding;
pub mod hud;
pub mod keys;
pub mod memos;
pub mod messages;
pub mod noises;
pub mod settings;

use plana_core::asset_path::PrefabPath;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_world::system::SystemStage;

use crate::flow::HorrorState;

pub struct HorrorSample;

plana_engine_library::game_library!(HorrorSample);

impl Game for HorrorSample {
    fn name(&self) -> &'static str {
        "horror_sample"
    }

    fn register_types(&self, types: &mut GameTypes) {
        flow::register_types(types);
        messages::register_types(types);
        keys::register_types(types);
        doors::register_types(types);
        drawers::register_types(types);
        memos::register_types(types);
        chaser::register_types(types);
        noises::register_types(types);
        hiding::register_types(types);
        hud::register_types(types);
        checkpoints::register_types(types);
        settings::register_types(types);
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(spawn_players);
        systems
            .add(SystemStage::Input, apply_player_character_input)
            .only_in(HorrorState::Playing);
        flow::add_systems(systems);
        keys::add_systems(systems);
        doors::add_systems(systems);
        drawers::add_systems(systems);
        memos::add_systems(systems);
        chaser::add_systems(systems);
        noises::add_systems(systems);
        hiding::add_systems(systems);
        hud::add_systems(systems);
        checkpoints::add_systems(systems);
        settings::add_systems(systems);
    }
}

/// The scene's first-person camera, which carries the flashlight, rides on the character.
fn spawn_players(mut spawns: PlayerSpawns) {
    let character = PrefabPath::from_text("game://prefabs/horror_character.prefab.json");
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &character);
    }
}
