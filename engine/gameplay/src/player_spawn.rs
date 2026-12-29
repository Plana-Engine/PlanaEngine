use std::f32::consts::TAU;

use log::warn;
use plana_core::asset_path::PrefabPath;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_physics::character::CharacterMovement;
use plana_physics::queries::{
    Physics, PhysicsQueryFilter, ProbeShape, Raycast, ShapeSweep, SweepHit,
};
use plana_world::components::{GAMEPLAY_WRITE, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::world::params::SceneName;
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect, SystemParam};

use crate::player::{Player, PlayerRuntime};

/// A place a joining player's character may start: this entity's position and facing (-Z).
#[derive(Clone, Debug, Reflect, Component)]
#[component(root_only, requires(Transform))]
pub struct PlayerStart {}

const OCCUPIED_RADIUS_M: f64 = 1.0;

/// Gives players their characters.
#[derive(SystemParam)]
pub struct PlayerSpawns<'w> {
    entities: &'w Entities,
    scene: SceneName<'w>,
    commands: Commands<'w>,
    starts: Query<'w, &'static Transform, With<PlayerStart>>,
    placed: Query<'w, &'static Transform>,
    characters: Query<'w, &'static CharacterMovement>,
    physics: Physics<'w>,
    players: Query<
        'w,
        (
            EntityId,
            &'static mut Player,
            Option<&'static PlayerRuntime>,
        ),
    >,
}

impl PlayerSpawns<'_> {
    /// Who joined and has not been through the game's player-joined systems yet.
    pub fn joining(&self) -> Vec<EntityId> {
        self.players
            .iter()
            .filter(|(.., runtime)| runtime.is_some_and(|runtime| runtime.joining))
            .map(|(player, ..)| player)
            .collect()
    }
    pub fn list(&self) -> Vec<EntityId> {
        self.players.iter().map(|(player, ..)| player).collect()
    }
    pub fn get_mut(&mut self, player: EntityId) -> Option<&mut Player> {
        self.players.get_mut(player).map(|(_, player, _)| player)
    }
    pub fn controlled_by(&self, player: EntityId) -> Option<EntityId> {
        let (_, player, _) = self.players.get(player)?;
        self.entities.resolve(&player.controlled)
    }

    /// The first `PlayerStart` that no other player's character stands on, or a free place beside the first one when
    /// there are more players than that.
    pub fn find_free_start(&self, for_player: EntityId) -> Option<Transform> {
        let taken: Vec<_> = self
            .players
            .iter()
            .filter(|&(player, ..)| player != for_player)
            .filter_map(|(_, player, _)| self.character_position(player.controlled?))
            .collect();
        let is_free = |place: &Transform| {
            taken
                .iter()
                .all(|character| character.distance_to(place.position) >= OCCUPIED_RADIUS_M)
        };
        if let Some(free) = self.starts.iter().find(|start| is_free(start)) {
            return Some(free.clone());
        }
        let start = self.starts.first()?;
        warn!(
            "Scene '{}' has fewer PlayerStarts than players: this one starts beside another",
            self.scene.0
        );
        let mut beside = self.places_beside(start);
        Some(beside.find(is_free).unwrap_or_else(|| start.clone()))
    }

    /// Where someone can walk to from the start in a straight line, the closest first.
    fn places_beside(&self, start: &Transform) -> impl Iterator<Item = Transform> {
        const DIRECTIONS: u32 = 8;
        const CHEST_M: f32 = 1.0;
        const DEEPEST_STEP_M: f64 = 0.5;
        let place_at = move |radius_m: f32, turn_rad: f32| {
            let way = start.rotation * Quat::from_rotation_y(turn_rad) * Vec3::NEG_Z * radius_m;
            let chest = |place: WorldPosition| place.translated(Vec3::Y * CHEST_M);
            let place = start.position.translated(way);
            let body = ShapeSweep {
                shape: ProbeShape::Sphere { radius_m: 0.4 },
                rotation: Quat::IDENTITY,
                start: chest(start.position),
                end: chest(place),
                filter: PhysicsQueryFilter::default(),
            };
            let down = Raycast {
                origin: chest(place),
                max_distance_m: f64::from(CHEST_M) + DEEPEST_STEP_M,
                ..Raycast::default()
            };
            let hits = self.physics.sweep_all(&body);
            let is_wall = |hit: &SweepHit| !self.characters.contains(hit.entity);
            let ground = self.physics.raycast_closest(&down)?;
            (!hits.iter().any(is_wall)).then(|| Transform {
                position: ground.position,
                ..start.clone()
            })
        };
        [1.2, 2.4].into_iter().flat_map(move |radius_m| {
            (0..DIRECTIONS)
                .filter_map(move |step| place_at(radius_m, TAU * step as f32 / DIRECTIONS as f32))
        })
    }

    /// The character of a player who joined in this tick is still a queued spawn.
    fn character_position(&self, character: EntityRef) -> Option<WorldPosition> {
        if let Some(entity) = self.entities.resolve(&character) {
            return self.placed.get(entity).map(|place| place.position);
        }
        self.commands
            .find_pending_spawn(&character)
            .map(|spawn| spawn.position)
    }

    /// The player steers a new character on a free `PlayerStart`, or nothing when there is none.
    pub fn spawn_at_start(&mut self, player: EntityId, prefab: &PrefabPath) {
        let options = self.find_free_start(player).map(|start| {
            let mut options = SpawnOptions::at(start.position);
            options.rotation = Some(start.rotation);
            options
        });
        let character = options.map(|options| self.commands.spawn_prefab(prefab, options));
        if let Some(player) = self.get_mut(player) {
            player.controlled = character;
        }
    }
}

pub fn end_player_joins(mut players: Query<&mut PlayerRuntime>) {
    for player in &mut players {
        player.joining = false;
    }
}

pub fn add_player_join_systems(systems: &mut Scheduler) {
    systems.add_with(&GAMEPLAY_WRITE, SystemStage::Input, end_player_joins);
}
