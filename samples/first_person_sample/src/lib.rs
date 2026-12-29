//! Walk around in first person and shoot balls that knock over a pile of crates.

mod looks;
mod shooting;

use plana_core::asset_path::PrefabPath;
use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::input_names::CharacterActions;
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_world::entity::EntityRef;
use plana_world::system::SystemStage;
use plana_world::{Component, InputActions, Reflect};

pub struct FirstPersonSample;

plana_dylib::game_library!(FirstPersonSample);

impl Game for FirstPersonSample {
    fn name(&self) -> &'static str {
        "first_person_sample"
    }

    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions(CharacterActions {
            crouch: Some(InputAction::Crouch),
            jump: Some(InputAction::Jump),
            sprint: Some(InputAction::Sprint),
            ..CharacterActions::default()
        });
        types.component::<WeaponHolder>();
        types.component::<ProjectileLauncher>();
        types.component::<FirstPersonModel>();
        types.component::<Projectile>();
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(spawn_players);
        systems.add(SystemStage::Input, apply_player_character_input);

        systems.add(SystemStage::PrePhysics, shooting::fire_projectiles);
        systems
            .add(SystemStage::PrePhysics, shooting::launch_projectiles)
            .after(shooting::fire_projectiles);
        systems.add(SystemStage::PostPhysics, shooting::record_projectile_hits);

        systems.add(SystemStage::PrePhysics, looks::show_first_person_models);
        systems.add(SystemStage::PrePhysics, looks::hide_own_body);
        systems
            .add(SystemStage::PostPhysics, looks::show_impacts)
            .after(shooting::record_projectile_hits);
    }
}

/// What the player can do besides moving and looking around; the keys are in input_bindings.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum InputAction {
    Crouch,
    Jump,
    PrimaryAction,
    Sprint,
}

/// First-person sample character that carries weapons as its ChildOf children and fires the equipped one
#[derive(Clone, Debug, Reflect, Component)]
pub struct WeaponHolder {
    pub equipped: Option<EntityRef>,
}

/// First-person sample weapon: while a player's character has it equipped (WeaponHolder), primary_action fires
/// physical balls along that character's first-person view
#[derive(Clone, Debug, Reflect, Component)]
pub struct ProjectileLauncher {
    #[field(default = true)]
    pub enabled: bool,
    #[field(default = 32.0)]
    pub launch_speed_mps: f32,
    #[field(default = 0.11, at_least = 0.01)]
    pub projectile_radius_m: f32,
    #[field(default = 3.0, at_least = 0.01)]
    pub projectile_mass_kg: f32,
    #[field(default = 6.0, at_least = 0.01)]
    pub projectile_lifetime_sec: f32,
    #[field(default = 0.15)]
    pub fire_interval_sec: f32,
    #[field(default = 0.7)]
    pub muzzle_distance_m: f32,
    /// 0 = no limit
    #[field(default = 24)]
    pub max_live_projectiles: u32,
    /// What the shooter's camera shows of the weapon
    pub first_person_model: Option<PrefabPath>,
    pub impact_effect: Option<PrefabPath>,

    #[field(transient, read_only)]
    pub cooldown_remaining_sec: f32,
    // A shot is the word of the player who fired it.
    #[field(transient, read_only, replicated(owner))]
    pub shots_fired: u32,
    /// Eye position at the last shot
    #[field(transient, read_only, replicated(owner))]
    pub aim_position: WorldPosition,
    /// Direction of the last shot
    #[field(transient, read_only, replicated(owner))]
    pub aim_direction: Vec3,
    /// Shots that a ball was made for; it catches up with shots_fired
    #[field(transient, read_only)]
    pub shots_launched: u32,
}

/// What a first-person camera shows of the weapon its character has equipped; looks only, spawned under the camera
/// from the weapon's FirstPersonModel prefab
#[derive(Clone, Debug, Reflect, Component)]
pub struct FirstPersonModel {
    pub weapon: EntityRef,
    pub muzzle_flash: Option<EntityRef>,
}

/// First-person sample ball fired by a ProjectileLauncher; removed when its lifetime runs out
#[derive(Clone, Debug, Reflect, Component)]
pub struct Projectile {
    #[field(replicated)]
    pub launcher: EntityRef,
    pub remaining_lifetime_sec: f32,
    pub shot_number: u32,
    #[field(transient, read_only, replicated)]
    pub first_hit: Option<EntityRef>,
    #[field(transient, read_only, replicated)]
    pub hit_position: WorldPosition,
    /// Away from what it hit
    #[field(transient, read_only, replicated)]
    pub hit_normal: Vec3,
    /// This machine has shown the impact effect
    #[field(transient, read_only)]
    pub showed_impact: bool,
}

fn spawn_players(mut spawns: PlayerSpawns) {
    let character = PrefabPath::new("game://prefabs/first_person_character.prefab.json");
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &character);
    }
}
