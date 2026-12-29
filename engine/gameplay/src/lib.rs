//! What games are made of: states, players, cameras, interaction, saves, and the interface of a game to the engine.

mod break_dust;
pub mod camera_rig;
pub mod camera_shake;
pub mod character_systems;
mod debug_lines;
pub mod follow_lag;
pub mod game;
pub mod game_state;
pub mod ground_marks;
pub mod hits;
pub mod input_names;
pub mod interaction;
pub mod kinematic_mover;
pub mod multiplayer;
pub mod player;
pub mod player_character_input;
pub mod player_spawn;
pub mod save_game;
pub mod scene_loading;
pub mod ui;
pub mod view_text;

use plana_world::scheduler::Scheduler;
use plana_world::world::World;

/// The types of every module here except the ones a game brings.
pub fn register_types(world: &mut World) {
    game_state::register_game_state_types(world);
    player::register_player_types(world);
    input_names::register_input_names(world);
    save_game::register_save_game_types(world);
    multiplayer::register_multiplayer_types(world);
    scene_loading::register_scene_loading_types(world);
    ui::register_ui_types(world);
    kinematic_mover::register_kinematic_mover_types(world);
    camera_rig::register_camera_rig_types(world);
    camera_shake::register_camera_shake_types(world);
    interaction::register_interaction_types(world);
    hits::register_hit_types(world);
    character_systems::register_character_types(world);
}

pub fn add_systems(systems: &mut Scheduler) {
    camera_rig::add_camera_rig_systems(systems);
    follow_lag::add_follow_lag_systems(systems);
    camera_shake::add_camera_shake_systems(systems);
    game_state::add_game_state_systems(systems);
    player_spawn::add_player_join_systems(systems);
    ui::add_ui_action_systems(systems);
    save_game::add_save_game_systems(systems);
    kinematic_mover::add_kinematic_mover_systems(systems);
    interaction::add_interaction_systems(systems);
    hits::add_hit_systems(systems);
    character_systems::add_character_systems(systems);
    break_dust::add_break_dust_systems(systems);
    debug_lines::add_debug_line_systems(systems);
    ground_marks::add_ground_mark_systems(systems);
}
