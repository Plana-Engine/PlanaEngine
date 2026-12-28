//! A chaser is two entities, like a player and their character: the body (mesh, senses, navigation) and its AI
//! controller (`Chaser` and the behavior). A level holds both from the start, or a `ChaserStart`, where they appear the
//! first time the player picks up a key. That marker may play a cutscene, which the chaser waits for; a loaded
//! checkpoint brings it back without one.
//!
//! The behavior file moves the controller between three states on what the body perceives, and `steer_chaser` walks the
//! body on the navigation mesh:
//! - patrol: from the nearest `ChaserPatrolPoint` on along their links
//! - chase: to where it last saw a player character; 8 s without sight it searches
//! - search: to where it last saw or heard something, then to four spots around it; 15 s later it patrols again
//!
//! It never runs, opens the unlocked doors in its way and catches a player it sees within `catch_distance_m`.

use plana_ai::behavior::{AiController, BehaviorRuntime};
use plana_ai::navigation::components::{
    NavigationAgentRuntime, NavigationAgentStatus, NavigationMoveRequest,
};
use plana_ai::perception::PerceptionRuntime;
use plana_core::asset_path::PrefabPath;
use plana_core::game_timer::GameTimer;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{SceneLoadRequest, state_name};
use plana_gameplay::interaction::InteractRequest;
use plana_gameplay::player::Players;
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_gameplay::save_game::{LoadGameRequest, SaveSlotOperation, SaveSlotResultMessage};
use plana_physics::character::CharacterMoveInput;
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast};
use plana_world::components::{
    GlobalTransform, SequencePlayRequest, SequencePlayer, SequencePlayerRuntime, Transform,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Messages, Res, Sender};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect};

use crate::ai_showcase::hiding::HidingSpot;
use crate::interaction_showcase::doors::{Door, OPEN};
use crate::play::PlayState;
use crate::play::checkpoints::{Checkpoint, checkpoint_slot};
use crate::play::messages::{KeyPickedUpMessage, PlayerCaughtMessage};

/// Showcase: marker where the chaser appears with the first key
#[derive(Clone, Debug, Reflect, Component)]
pub struct ChaserStart {}

/// Showcase: a stop of the chaser's patrol and the stop after it
#[derive(Clone, Debug, Reflect, Component)]
pub struct ChaserPatrolPoint {
    pub next: Option<EntityRef>,
}

/// Showcase: a chaser: patrols, chases what it sees and searches where it lost it or heard something
/// (game://behaviors/chaser.behavior.json); catches within CatchDistanceM
#[derive(Clone, Debug, Reflect, Component)]
pub struct Chaser {
    #[field(default = 1.2, at_least = 0.0)]
    pub patrol_speed_mps: f32,
    #[field(default = 1.9, at_least = 0.0)]
    pub chase_speed_mps: f32,
    #[field(default = 1.2, at_least = 0.0)]
    pub catch_distance_m: f32,
    #[field(default = 2.0, at_least = 0.0)]
    pub search_spot_distance_m: f32,
    /// Chasing: how far the target may move from the walk's destination before a new walk starts
    #[field(default = 0.5, at_least = 0.0)]
    pub chase_retarget_m: f64,
    /// Patrolling or searching: how far the destination may move before a new walk starts, and how close to a place an
    /// ended walk's destination must be to count as a walk there
    #[field(default = 0.05, at_least = 0.0)]
    pub retarget_m: f64,
    /// How far ahead along its path the chaser finds a closed door to open
    #[field(default = 1.0, at_least = 0.0)]
    pub door_reach_m: f64,
    /// Height above the body's origin of the ray that looks for a door
    #[field(default = 1.0)]
    pub door_handle_height_m: f64,
    #[field(default = GameTimer::once(2.0))]
    pub restart_timer: GameTimer,
    #[field(transient, read_only)]
    pub patrol_stop: Option<EntityRef>,
    #[field(transient, read_only)]
    pub last_known_position: WorldPosition,
    /// The spot walked to now: 0 = LastKnownPosition, then 1 to 4 around it, again from 1
    #[field(transient, read_only)]
    pub search_spot: u32,
    /// Stands still until the reveal cutscene ends
    #[field(transient, read_only)]
    pub waits_for_reveal: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ChaserState {
    Patrol,
    Chase,
    Search,
}

impl ChaserState {
    pub fn of(behavior_state: Option<StringId>) -> Self {
        match behavior_state.map(StringId::text) {
            Some("chase") => Self::Chase,
            Some("search") => Self::Search,
            _ => Self::Patrol,
        }
    }
}

pub fn horizontal_distance_m(a: WorldPosition, b: WorldPosition) -> f64 {
    (a.x - b.x).hypot(a.z - b.z)
}

const SEARCH_SPOTS_AROUND: u32 = 4;

impl Chaser {
    pub fn speed_mps(&self, state: ChaserState) -> f32 {
        match state {
            ChaserState::Chase => self.chase_speed_mps,
            ChaserState::Patrol | ChaserState::Search => self.patrol_speed_mps,
        }
    }

    pub fn is_catching(&self, from: WorldPosition, seen_player: WorldPosition) -> bool {
        horizontal_distance_m(from, seen_player) <= f64::from(self.catch_distance_m)
    }

    /// Where the chaser searches now.
    pub fn search_position(&self) -> WorldPosition {
        let Some(around) = self.search_spot.checked_sub(1) else {
            return self.last_known_position;
        };
        let direction = match around % SEARCH_SPOTS_AROUND {
            0 => Vec3::NEG_Z,
            1 => Vec3::X,
            2 => Vec3::Z,
            _ => Vec3::NEG_X,
        };
        self.last_known_position
            .translated(direction * self.search_spot_distance_m)
    }

    /// Goes on to the next spot once the walk to this one has ended.
    pub fn update_search_spot(
        &mut self,
        state: ChaserState,
        walk: Option<&NavigationAgentRuntime>,
    ) {
        if state != ChaserState::Search {
            self.search_spot = 0;
        } else if self.has_walk_ended_at(walk, self.search_position()) {
            self.search_spot = self.search_spot % SEARCH_SPOTS_AROUND + 1;
        }
    }

    /// Whether a walk to the place has ended, arrived or not.
    pub fn has_walk_ended_at(
        &self,
        walk: Option<&NavigationAgentRuntime>,
        place: WorldPosition,
    ) -> bool {
        walk.is_some_and(|walk| {
            !matches!(
                walk.status,
                NavigationAgentStatus::Idle | NavigationAgentStatus::Moving
            ) && walk.destination.distance_to(place) <= self.retarget_m
        })
    }

    /// What the chaser sees counts more than what it hears; a new sound starts the search over around it.
    fn notice(&mut self, entities: &Entities, senses: &PerceptionRuntime) {
        if entities.resolve(&senses.seen).is_some() {
            self.last_known_position = senses.seen_position;
        } else if senses.heard_level_fraction > 0.0
            && self.last_known_position != senses.heard_position
        {
            self.last_known_position = senses.heard_position;
            self.search_spot = 0;
        }
    }
}

/// A loaded checkpoint brings the chaser back to its marker: where it stood may be too close to a player who starts
/// over.
#[allow(clippy::too_many_arguments)]
fn spawn_chaser(
    entities: &Entities,
    keys: Messages<KeyPickedUpMessage>,
    checkpoint: Res<Checkpoint>,
    chasers: Query<EntityId, With<Chaser>>,
    mut starts: Query<(EntityId, &Transform, Option<&mut SequencePlayer>), With<ChaserStart>>,
    commands: Commands,
    mut cutscenes: Sender<SequencePlayRequest>,
) {
    let is_first_key = !keys.is_empty();
    if !(is_first_key || checkpoint.reached) || chasers.first().is_some() {
        return;
    }
    let Some((start, place, reveal)) = (&mut starts).into_iter().next() else {
        return;
    };
    let body = commands.spawn_prefab(
        &PrefabPath::from_text("game://prefabs/ai_showcase/chaser.prefab.json"),
        SpawnOptions::at(place.position)
            .with_rotation(place.rotation)
            .with_name("Chaser"),
    );
    let reveal = reveal.filter(|_| is_first_key);
    let waits_for_reveal = reveal.is_some();
    if let Some(reveal) = reveal {
        // The track "Chaser" of the cutscene moves the body spawned just now.
        reveal.bindings.insert(StringId::new("Chaser"), body);
        cutscenes.send(SequencePlayRequest {
            target: entities.make_ref(start),
            time_sec: Some(0.0),
            ..SequencePlayRequest::default()
        });
    }
    commands.spawn_prefab(
        &PrefabPath::from_text("game://prefabs/ai_showcase/chaser_controller.prefab.json"),
        SpawnOptions::default()
            .edit_root::<AiController>(move |controller| controller.controlled = Some(body))
            .edit_root::<Chaser>(move |chaser| chaser.waits_for_reveal = waits_for_reveal),
    );
}

/// Walks on to the next stop once the walk to this one has ended. `None` in a level without a patrol stop.
fn update_patrol_stop(
    entities: &Entities,
    points: &Query<(EntityId, &ChaserPatrolPoint, &GlobalTransform)>,
    chaser: &mut Chaser,
    from: WorldPosition,
    walk: Option<&NavigationAgentRuntime>,
) -> Option<WorldPosition> {
    let distance_m = |place: &GlobalTransform| from.distance_to(place.position);
    let point_of = |stop: Option<EntityRef>| points.get(entities.resolve(&stop)?);
    let mut stop = point_of(chaser.patrol_stop).or_else(|| {
        points
            .iter()
            .min_by(|(.., a), (.., b)| distance_m(a).total_cmp(&distance_m(b)))
    })?;
    if chaser.has_walk_ended_at(walk, stop.2.position)
        && let Some(next) = point_of(stop.1.next)
    {
        stop = next;
    }
    chaser.patrol_stop = entities.find_ref(stop.0);
    Some(stop.2.position)
}

fn steer_chaser(
    entities: &Entities,
    mut chasers: Query<(&AiController, &mut Chaser, Option<&BehaviorRuntime>)>,
    mut bodies: Query<(
        &Transform,
        &mut CharacterMoveInput,
        Option<&NavigationAgentRuntime>,
        Option<&PerceptionRuntime>,
    )>,
    reveals: Query<&SequencePlayerRuntime, With<ChaserStart>>,
    points: Query<(EntityId, &ChaserPatrolPoint, &GlobalTransform)>,
    mut walks: Sender<NavigationMoveRequest>,
) {
    let has_reveal_ended = reveals
        .first()
        .is_some_and(|reveal| reveal.started && !reveal.is_running());
    for (steers, chaser, behavior) in &mut chasers {
        let Some(body) = entities.resolve(&steers.controlled) else {
            continue;
        };
        let Some((place, input, walk, senses)) = bodies.get_mut(body) else {
            continue;
        };
        chaser.waits_for_reveal &= !has_reveal_ended;
        if chaser.waits_for_reveal {
            continue;
        }

        let state = behavior.map_or(ChaserState::Patrol, |behavior| {
            ChaserState::of(behavior.state)
        });
        input.move_speed_mps = chaser.speed_mps(state);
        if let Some(senses) = senses {
            chaser.notice(entities, senses);
        }
        chaser.update_search_spot(state, walk);

        let destination = match state {
            ChaserState::Chase => Some(chaser.last_known_position),
            ChaserState::Search => Some(chaser.search_position()),
            ChaserState::Patrol => {
                update_patrol_stop(entities, &points, chaser, place.position, walk)
            }
        };
        let Some(destination) = destination else {
            continue;
        };
        let tolerance_m = match state {
            ChaserState::Chase => chaser.chase_retarget_m,
            ChaserState::Patrol | ChaserState::Search => chaser.retarget_m,
        };
        let walks_there = walk.is_some_and(|walk| {
            walk.status != NavigationAgentStatus::Idle
                && walk.destination.distance_to(destination) <= tolerance_m
        });
        if !walks_there {
            walks.send(NavigationMoveRequest {
                agent: entities.make_ref(body),
                destination,
            });
        }
    }
}

pub(crate) fn open_doors_for_chaser(
    entities: &Entities,
    chasers: Query<(&AiController, &Chaser)>,
    bodies: Query<(&Transform, &NavigationAgentRuntime)>,
    doors: Query<&Door>,
    hiding_spots: Query<&HidingSpot>,
    physics: Physics,
    mut interactions: Sender<InteractRequest>,
) {
    for (steers, chaser) in &chasers {
        let Some(body) = entities.resolve(&steers.controlled) else {
            continue;
        };
        let Some((place, walk)) = bodies.get(body) else {
            continue;
        };
        let corner = walk.corners.get(walk.next_corner as usize);
        let Some(corner) = corner.filter(|_| walk.status == NavigationAgentStatus::Moving) else {
            continue;
        };
        let ahead = corner.offset_from(place.position).as_vec3();
        let mut origin = place.position;
        origin.y += chaser.door_handle_height_m;
        let hit = physics.raycast_closest(&Raycast {
            origin,
            direction: Vec3::new(ahead.x, 0.0, ahead.z),
            max_distance_m: chaser.door_reach_m,
            filter: PhysicsQueryFilter {
                ignore: &[body],
                ..PhysicsQueryFilter::default()
            },
        });
        let Some((entity, door)) = hit.and_then(|hit| Some((hit.entity, doors.get(hit.entity)?)))
        else {
            continue;
        };
        let target = entities.make_ref(entity);
        let shuts_hiding_spot = hiding_spots.iter().any(|spot| spot.door == target);
        if !door.open && door.can_operate(None) && !shuts_hiding_spot {
            interactions.send(InteractRequest {
                interactor: entities.make_ref(body),
                target,
                action: Some(StringId::new(OPEN)),
                ..InteractRequest::default()
            });
        }
    }
}

/// The nearest player character, when the chaser sees that one.
fn catch_player(
    entities: &Entities,
    players: Players,
    chasers: Query<(&AiController, &Chaser)>,
    bodies: Query<(&Transform, &PerceptionRuntime)>,
    places: Query<&Transform>,
    mut catches: MessageWriter<PlayerCaughtMessage>,
) {
    for (steers, chaser) in &chasers {
        let Some(body) = entities.resolve(&steers.controlled) else {
            continue;
        };
        let Some((from, senses)) = bodies.get(body) else {
            continue;
        };
        let nearest = players
            .iter()
            .filter_map(|(_, player)| {
                let character = players.controlled_by(player)?;
                Some((character, places.get(character)?.position))
            })
            .min_by(|(_, a), (_, b)| {
                let distance_m = |to| from.position.distance_to(to);
                distance_m(*a).total_cmp(&distance_m(*b))
            });
        if let Some((character, position)) = nearest
            && entities.resolve(&senses.seen) == Some(character)
            && chaser.is_catching(from.position, position)
        {
            catches.write(PlayerCaughtMessage {
                chaser: entities.make_ref(body),
                character: entities.make_ref(character),
            });
        }
    }
}

fn restart_after_catch(
    time: Res<FixedTime>,
    checkpoint: Res<Checkpoint>,
    save_results: Messages<SaveSlotResultMessage>,
    mut chasers: Query<&mut Chaser>,
    mut scenes: Sender<SceneLoadRequest>,
    mut saves: Sender<LoadGameRequest>,
) {
    let has_load_failed = save_results.iter().any(|result| {
        result.operation == SaveSlotOperation::Load
            && result.slot == checkpoint_slot()
            && !result.succeeded()
    });
    let mut is_time = has_load_failed;
    for chaser in &mut chasers {
        is_time |= chaser.restart_timer.tick(time.delta_sec);
    }
    if !is_time {
        return;
    }
    if checkpoint.reached && !has_load_failed {
        saves.send(LoadGameRequest {
            slot: checkpoint_slot(),
        });
    } else {
        scenes.send(SceneLoadRequest {
            next_state: Some(state_name(PlayState::Playing)),
            ..SceneLoadRequest::default()
        });
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ChaserStart>();
    types.component::<ChaserPatrolPoint>();
    types.component::<Chaser>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, spawn_chaser)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Input, steer_chaser)
        .after(apply_player_character_input)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::PrePhysics, open_doors_for_chaser)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, catch_player)
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, restart_after_catch)
        .only_in(PlayState::Caught);
}
