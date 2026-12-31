//! Keeps only the part of a level in the world that is near the players and the camera. What is far and stands still is
//! parked: out of the world as it is, until someone comes near.
//!
//! What is parked follows from the world alone and never from how fast files load, so that a replay and a rewind play the
//! same.

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;
use std::sync::Arc;

use plana_ai::navigation::components::{
    NavigationAgent, NavigationAgentRuntime, NavigationSurface,
};
use plana_ai::navigation::navigation_state::{NavigationArea, Outpost};
use plana_asset::asset_manager::AssetManager;
use plana_asset::far_mesh::FarMeshOrder;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, Reflect as _, read_enum};
use plana_core::sections;
use plana_core::uuid::Uuid;
use plana_gameplay::player::Player;
use plana_gameplay::player_spawn::PlayerStart;
use plana_physics::character::{
    CharacterExternalControl, CharacterMovement, CharacterMovementRuntime, CharacterMovementState,
};
use plana_physics::components::{BodyMotionKind, Collider, ColliderShapeKind, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_render_extract::{Clouds, Fog, PostProcess, PostProcessVolume, SkyAtmosphere, SkyColors};
use plana_water::components::{River, Sea, SeaShore, StillWater};
use plana_world::NamedEnum;
use plana_world::components::{
    AmbientSound, Camera, ChildOf, Decal, DirectionalLight, Environment, GlobalOutOfSight,
    GlobalTransform, Mesh, ParticleEffect, PointLight, PreviousGlobalTransformRuntime,
    RUNTIME_WRITE, RectLight, ReflectionProbe, Replicated, SequencePlayer, SpotLight,
};
use plana_world::entity::EntityId;
use plana_world::links::{parse_link, visit_links};
use plana_world::pool::Component;
use plana_world::query::Without;
use plana_world::world::{ParkedEntities, Resource, World};
use plana_world::world_systems::ActiveCamera;
use rayon::prelude::*;
use rustc_hash::{FxHashMap, FxHashSet};

use crate::entity_bounds::{Bounds, ThingMeasure};
use crate::far_view::file::{bounds_to_json, numbers, read_bounds, read_numbers};
use crate::far_view::{FarPicture, FarView, FarViewMaker};
use crate::level_file::{Comparison, LevelFile, ParkedUnit, UnitFile};
use crate::level_ground::take_ground_apart;
use crate::scene_assets::collect_paths;

const CELL_M: f64 = 128.0;
/// A thing on the edge of a cell is in or out for a while, not in turns.
const STILL: Reach = Reach {
    in_at_once_m: 224.0,
    in_m: 256.0,
    out_m: 288.0,
};
pub(crate) const STILL_IN_M: f64 = STILL.in_at_once_m;
/// What can move and rests goes once its longest side is as small as this many pixels of a picture 1080 pixels high.
const LEAST_SEEN_PX: f64 = 4.0;
/// Of 1 m, 1 m away, in that picture with a view of 60 degrees.
const PX_AT_1_M: f64 = 935.0;
/// So near, even the smallest is there.
const LEAST_OUT_M: f64 = 224.0;
/// It comes back this much nearer.
const IN_PER_OUT: f64 = 6.0 / 7.0;
/// What falls or walks keeps the cells this near to it.
const GROUND_REACH_M: f64 = 32.0;
/// What moves brings in what it may push so near to it.
const PUSH_REACH_M: f64 = 16.0;
/// The files of what is this near to it begin to load.
const GROUND_LOAD_M: f64 = 96.0;
/// The files of a unit begin to load here, and are given back past the second distance.
const LOAD_M: f64 = 384.0;
const UNLOAD_M: f64 = 448.0;
/// What can move may come in farther away: its files have this way to load.
const LOAD_AHEAD_M: f64 = LOAD_M - STILL.in_m;
/// NPCs find their way this near to the players, and in a smaller area around each NPC that is farther away.
const NAVIGATION_REACH_M: f64 = 448.0;
const NAVIGATION_ORIGIN_GRID_M: f64 = 1024.0;
/// A still thing that the game carried away leaves its cell.
const CARRIED_AWAY_M: f64 = 1.0;
/// Of what can move; each costs time.
const MOST_PARKED_IN_A_TICK: usize = 64;
/// Less in a tick is no motion.
const LEAST_STEP_M: f64 = 1.0e-4;
const LEAST_TURN: f32 = 1.0e-9;

#[expect(clippy::struct_field_names)]
struct Reach {
    /// Comes into the world in the tick that sees it this near.
    in_at_once_m: f64,
    /// Comes into the world, one unit a tick.
    in_m: f64,
    out_m: f64,
}

impl Reach {
    /// Of what can move and is so long.
    fn of_mover(longest_m: f64) -> Self {
        let out_m = (longest_m * PX_AT_1_M / LEAST_SEEN_PX).max(LEAST_OUT_M);
        let in_m = out_m * IN_PER_OUT;
        Self {
            in_at_once_m: in_m,
            in_m,
            out_m,
        }
    }
}

/// An entity without a parent, and all that hangs under it.
#[derive(Clone, Copy)]
struct Thing {
    root: EntityId,
    place: DVec3,
}

/// What has to be there before a unit comes into the world.
#[derive(Clone, Default)]
pub(crate) struct UnitNeeds {
    /// The content files that its entities name.
    pub files: BTreeSet<String>,
    /// The colliders of a mesh, which take long to make, how they move and the scales of their entities.
    pub collider_meshes: Vec<(Collider, BodyMotionKind, Vec3)>,
}

impl UnitNeeds {
    fn join(&mut self, other: Self) {
        self.files.extend(other.files);
        self.collider_meshes.extend(other.collider_meshes);
    }
}

/// What the things of a unit do.
#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Motion {
    #[default]
    Still,
    /// Lies where it fell or where the game put it until something pushes it.
    Falls,
    /// The game moves it.
    Driven,
    /// A character that finds its way: it goes on where nobody sees it, without physics.
    FindsWay,
    /// Any other character. Without a way it would need all of its physics to go on, so it goes with the distance alone,
    /// unless something links to it.
    Walks,
}

impl Motion {
    /// It is parked once it has rested so long far away. A lift waits longer on a floor than a box on the ground.
    fn rest_sec(self) -> f64 {
        match self {
            Self::Still | Self::Falls | Self::FindsWay | Self::Walks => 0.25,
            Self::Driven => 30.0,
        }
    }
    /// Whether it may set out by itself, so that a play has it in the world from the first tick on.
    fn sets_out(self) -> bool {
        matches!(self, Self::Driven | Self::FindsWay)
    }
}

/// What comes and goes together: the still things of a cell, one still thing too large for a cell, or one that can
/// move.
#[derive(Clone)]
struct Unit {
    things: Rc<Vec<Thing>>,
    /// Of a unit that can move, where it was when the level was divided or it was parked.
    bounds: Bounds,
    motion: Motion,
    /// Game time from which on it has not moved, while it is far.
    rests_since_sec: Option<f64>,
    needs: Rc<UnitNeeds>,
    parked: Option<ParkedUnit>,
    /// As the play began with it; `None` when no file has it.
    file: Option<Arc<UnitFile>>,
}

impl Unit {
    fn can_move(&self) -> bool {
        self.motion != Motion::Still
    }
    fn reach(&self) -> Reach {
        if self.can_move() {
            Reach::of_mover((self.bounds.max - self.bounds.min).max_element())
        } else {
            STILL
        }
    }
    fn begins_in_world(&self, distance_m: f64, is_host: bool, pushing: &NearPlaces) -> bool {
        distance_m <= self.reach().out_m
            || (is_host && self.motion.sets_out())
            || (self.can_move() && pushing.are_near(&self.bounds))
    }
    /// Its files begin to load here, and are given back past the second distance.
    fn loads_at_m(&self) -> (f64, f64) {
        let load_m = (self.reach().in_m + LOAD_AHEAD_M).max(LOAD_M);
        (load_m, load_m + UNLOAD_M - LOAD_M)
    }
    fn bounds_now(&self, world: &World) -> Bounds {
        let mover = self
            .things
            .first()
            .filter(|_| self.can_move() && self.parked.is_none());
        let place = mover.and_then(|thing| place_of(world, thing.root));
        match (mover, place) {
            (Some(thing), Some(place)) => self.bounds.moved_by(place - thing.place),
            _ => self.bounds,
        }
    }
}

/// The level of the open scene, divided for the play.
#[derive(Clone, Default, Resource)]
pub(crate) struct DividedLevel {
    /// Snapshots share those that did not change since.
    units: Vec<Rc<Unit>>,
    /// The still units over each square of the ground.
    ground: Rc<FxHashMap<(i64, i64), Vec<usize>>>,
    far_view: Rc<FarView>,
    /// The ground that the scene file does not have by itself, in order.
    ground_pieces: Rc<Vec<EntityId>>,
}

/// What a tick took out of the world and brought back.
#[derive(Default)]
pub(crate) struct LevelChange {
    pub parked: Vec<ParkedUnit>,
    pub back: Vec<Arc<ParkedEntities>>,
    /// Those of `parked` whose file may have the same.
    pub to_compare: Vec<Comparison>,
}

/// Whether a unit has to be ready.
pub(crate) enum UnitNeed {
    /// The next tick has the unit in the world.
    Now(Rc<UnitNeeds>),
    Soon(Rc<UnitNeeds>),
    /// What is loaded stays.
    Kept,
    None,
}

fn as_vector(position: WorldPosition) -> DVec3 {
    position.offset_from(WorldPosition::default())
}
fn place_of(world: &World, entity: EntityId) -> Option<DVec3> {
    Some(as_vector(world.get::<GlobalTransform>(entity)?.position))
}
fn find_places<T: Component>(world: &World) -> Vec<DVec3> {
    let entities = world.query::<(EntityId, &T)>();
    let entities = entities.iter().map(|(entity, _)| entity);
    entities
        .filter_map(|entity| place_of(world, entity))
        .collect()
}
fn square_of(coordinate: f64) -> i64 {
    (coordinate / CELL_M).floor() as i64
}

fn squares_over(min: DVec3, max: DVec3) -> impl Iterator<Item = (i64, i64)> {
    let along_z = square_of(min.z)..=square_of(max.z);
    (square_of(min.x)..=square_of(max.x)).flat_map(move |x| along_z.clone().map(move |z| (x, z)))
}

/// Seen from above: below someone who flies is still the ground.
fn level_distance_m(bounds: &Bounds, place: DVec3) -> f64 {
    let outside = (bounds.min - place)
        .max(place - bounds.max)
        .max(DVec3::ZERO);
    outside.x.hypot(outside.z)
}
fn nearest_m(bounds: &Bounds, places: &[DVec3]) -> f64 {
    let distances = places.iter().map(|&place| level_distance_m(bounds, place));
    distances.fold(f64::INFINITY, f64::min)
}

/// What the players control: on the host of a multiplayer game those of all machines, as it decides what happens around
/// them, and elsewhere those of this machine.
fn list_controlled(world: &World) -> Vec<Uuid> {
    let entities = world.entities();
    let players = world.query::<(EntityId, &Player)>();
    let players = players.iter().filter(|&(player, it)| {
        let owner = world.get::<Replicated>(player).map(|it| it.owner_peer);
        // Who left may come back to their character, but looks at nothing until then.
        it.connected && (entities.is_host() || owner == Some(entities.local_peer()))
    });
    players
        .filter_map(|(_, player)| Some(player.controlled.as_ref()?.id))
        .collect()
}

/// Those that meet the ground and things.
fn list_characters(world: &World) -> Vec<EntityId> {
    let characters =
        world.query_filtered::<(EntityId, &CharacterMovement), Without<GlobalOutOfSight>>();
    characters.iter().map(|(entity, _)| entity).collect()
}

/// Whether the character does nothing but stand or walk where the navigation sends it.
fn only_finds_its_way(world: &World, entity: EntityId) -> bool {
    use CharacterMovementState::{Crouching, Grounded};
    let is_on_its_feet = |now: &CharacterMovementRuntime| {
        let is_carried = now.ground_velocity_mps != Vec3::ZERO;
        matches!(now.state, Grounded | Crouching) && !now.is_launched && !is_carried
    };
    world.has::<NavigationAgent>(entity)
        && (world.get::<CharacterMovement>(entity)).is_some_and(|it| it.enabled)
        && (world.get::<CharacterMovementRuntime>(entity)).is_none_or(is_on_its_feet)
        && !world.has::<CharacterExternalControl>(entity)
        && !world.is_steered_elsewhere(entity)
}

/// The characters that are too small to see from everywhere, which go on without physics, and those among them that are
/// about to come back.
#[derive(Default)]
struct Unseen {
    all: BTreeSet<EntityId>,
    coming: Vec<DVec3>,
}

fn find_unseen(world: &World, viewers: &[DVec3]) -> Unseen {
    let mut unseen = Unseen::default();
    let walkers = world.query::<(
        EntityId,
        &CharacterMovement,
        &NavigationAgent,
        &GlobalTransform,
    )>();
    for (entity, movement, _, place) in &walkers {
        let was_unseen = world.has::<GlobalOutOfSight>(entity);
        let at = as_vector(place.position);
        let distance_m = nearest_m(&Bounds::around(at, 0.0), viewers);
        let height_m = 2.0 * movement.capsule(false, place.scale).half_height_m();
        let reach = Reach::of_mover(height_m.into());
        let is_far = if viewers.is_empty() {
            was_unseen
        } else if was_unseen {
            distance_m >= reach.in_m
        } else {
            distance_m > reach.out_m
        };
        if is_far && only_finds_its_way(world, entity) {
            unseen.all.insert(entity);
            if distance_m < reach.in_m + LOAD_AHEAD_M {
                unseen.coming.push(at);
            }
        }
    }
    unseen
}

fn mark_unseen(world: &mut World, viewers: &[DVec3]) {
    let unseen = find_unseen(world, viewers).all;
    let marked = world.query::<(EntityId, &GlobalOutOfSight)>();
    let marked: BTreeSet<_> = marked.iter().map(|(entity, _)| entity).collect();
    for &entity in marked.difference(&unseen) {
        world.remove_with::<GlobalOutOfSight>(&RUNTIME_WRITE, entity);
    }
    for &entity in unseen.difference(&marked) {
        world.insert_with(&RUNTIME_WRITE, entity, GlobalOutOfSight {});
    }
}
fn falls(world: &World, mover: EntityId) -> bool {
    let body = world.get::<RigidBody>(mover);
    body.is_some_and(|body| body.motion_kind == BodyMotionKind::Dynamic)
}
fn places_of(world: &World, entities: impl IntoIterator<Item = EntityId>) -> Vec<DVec3> {
    let entities = entities.into_iter();
    entities
        .filter_map(|entity| place_of(world, entity))
        .collect()
}

/// Where everything is that would fall without a ground.
fn find_heavy(world: &World) -> Vec<DVec3> {
    let bodies = world.list_movers().into_iter();
    let bodies = bodies.filter(|&mover| falls(world, mover));
    places_of(world, bodies.chain(list_characters(world)))
}

/// The same for the next tick.
fn find_heavy_soon(world: &World, unseen: &Unseen) -> Vec<DVec3> {
    let marked = world.query::<(EntityId, &GlobalOutOfSight)>();
    let marked = marked.iter().map(|(entity, _)| entity);
    let coming_back = marked.filter(|entity| !unseen.all.contains(entity));
    let mut heavy = find_heavy(world);
    heavy.extend(places_of(world, coming_back));
    heavy
}

/// Whether it did in the last tick.
fn has_moved(world: &World, entity: EntityId) -> bool {
    let before = world.get::<PreviousGlobalTransformRuntime>(entity);
    let before = before.filter(|before| before.is_recorded);
    let (Some(before), Some(now)) = (before, world.get::<GlobalTransform>(entity)) else {
        return false;
    };
    let is_turned = 1.0 - before.rotation.dot(now.rotation).abs() > LEAST_TURN;
    is_turned || before.position.distance_to(now.position) > LEAST_STEP_M
}

/// Where everything is that may push something. On other machines than the host's nothing does.
fn find_pushing(world: &World) -> Vec<DVec3> {
    if !world.entities().is_host() {
        return Vec::new();
    }
    let movers = world.list_movers().into_iter();
    let moving = movers.filter(|&mover| has_moved(world, mover));
    places_of(world, moving.chain(list_characters(world)))
}

/// Places by the squares of the ground that they are near to.
struct NearPlaces {
    by_square: FxHashMap<(i64, i64), Vec<DVec3>>,
    reach_m: f64,
}
impl NearPlaces {
    fn new(places: &[DVec3], reach_m: f64) -> Self {
        let mut by_square: FxHashMap<_, Vec<_>> = FxHashMap::default();
        for &place in places {
            for square in squares_over(place - reach_m, place + reach_m) {
                by_square.entry(square).or_default().push(place);
            }
        }
        Self { by_square, reach_m }
    }
    fn are_near(&self, bounds: &Bounds) -> bool {
        squares_over(bounds.min, bounds.max).any(|square| {
            let places = self.by_square.get(&square).into_iter().flatten();
            places
                .into_iter()
                .any(|&place| level_distance_m(bounds, place) <= self.reach_m)
        })
    }
}

/// Where the game is looked at and played from. Before the first tick there are no characters yet, so it is every place
/// that they and the view can start from.
fn find_viewers(world: &World, play_began: bool) -> Vec<DVec3> {
    let mut viewers = Vec::new();
    if play_began {
        let controlled = list_controlled(world).into_iter();
        let controlled = controlled.filter_map(|id| world.entities().find_by_uuid(id));
        let camera = world.resource::<ActiveCamera>();
        let camera = camera.and_then(|camera| camera.entity);
        viewers.extend(controlled.chain(camera));
    } else {
        let mut places = find_places::<PlayerStart>(world);
        places.extend(find_places::<Camera>(world));
        return places;
    }
    let places = viewers.into_iter();
    places
        .filter_map(|entity| place_of(world, entity))
        .collect()
}

/// Where NPCs find their way. `None` while everything stays as it is.
pub(crate) fn find_navigation_area(
    world: &World,
    origin: WorldPosition,
    play_began: bool,
) -> Option<NavigationArea> {
    let places = find_viewers(world, play_began).into_iter();
    let around: Vec<_> = places
        .map(|place| (WorldPosition::default() + place, NAVIGATION_REACH_M))
        .collect();
    (!around.is_empty()).then_some(NavigationArea { around, origin })
}
/// Those that this machine leads and that need a mesh around them. Whoever is out of sight needs one only to find a way.
pub(crate) fn list_navigation_agents(world: &World) -> Vec<Outpost> {
    if !world.entities().is_host() {
        return Vec::new();
    }
    let agents = world.query::<(
        &NavigationAgentRuntime,
        &GlobalTransform,
        Option<&GlobalOutOfSight>,
    )>();
    let agents = agents.iter().filter(|(agent, place, out_of_sight)| {
        out_of_sight.is_none() || agent.waits_for_mesh(place.position)
    });
    let agents = agents.map(|(agent, place, out_of_sight)| {
        let is_for_a_way = out_of_sight.is_some();
        let place = if is_for_a_way {
            agent.middle_of_next_way(place.position)
        } else {
            place.position
        };
        Outpost {
            place,
            reach_m: agent.mesh_reach_m,
            is_for_a_way,
            last_way: agent.planned_mesh_version,
        }
    });
    agents.collect()
}

/// Where something stood a tick ago says nothing once it is away, and would make all that was ever near differ from the
/// file.
fn forget_last_tick(world: &mut World, parked: &FxHashMap<EntityId, usize>) {
    for &entity in parked.keys() {
        if let Some(last) =
            world.get_mut_with::<PreviousGlobalTransformRuntime>(&RUNTIME_WRITE, entity)
        {
            *last = PreviousGlobalTransformRuntime::default();
        }
    }
}

impl DividedLevel {
    /// Everything is in the world when this is asked. Also returns which meshes the far view of `scene` is made of.
    pub fn divide(world: &mut World, assets: &AssetManager, scene: &str) -> (Self, FarMeshOrder) {
        let before = world.resource::<Self>();
        let mut pieces = before.map_or_else(Vec::new, |level| level.ground_pieces.to_vec());
        pieces.extend(take_ground_apart(world, assets));
        world.sync_transforms();
        let mut divider = Divider::new(world);
        divider.read_entities(world);
        let (mut level, order) = divider.make_level(world, assets, scene);
        level.ground_pieces = Rc::new(pieces);
        (level, order)
    }

    /// What a picture from there shows in place of what is parked.
    pub fn show_far_view(&self, viewer: WorldPosition) -> FarPicture {
        let viewer = as_vector(viewer);
        self.far_view.show(
            |unit| self.units[unit].parked.is_some(),
            |bounds| level_distance_m(bounds, viewer),
            LOAD_M,
        )
    }

    /// The entities that come and go, as long as all of them are in the world.
    pub fn list_entities(&self, world: &World) -> FxHashSet<EntityId> {
        let things = self.units.iter().flat_map(|unit| &*unit.things);
        let roots: Vec<_> = things.map(|thing| thing.root).collect();
        world.with_descendants(&roots).into_iter().collect()
    }

    /// Nothing in it comes and goes.
    pub fn is_empty(&self) -> bool {
        self.units.is_empty()
    }
    /// Near the middle of the level, on a coarse grid, so that it stays when the level is edited. `None` without
    /// anything still.
    pub fn navigation_origin(&self) -> Option<WorldPosition> {
        let still = self.units.iter().filter(|unit| !unit.can_move());
        let level = still.map(|unit| unit.bounds).reduce(Bounds::joined_with)?;
        let middle = (level.center() / NAVIGATION_ORIGIN_GRID_M).round() * NAVIGATION_ORIGIN_GRID_M;
        Some(WorldPosition::default() + middle)
    }
    pub fn parked(&self) -> impl Iterator<Item = &ParkedUnit> {
        self.units.iter().filter_map(|unit| unit.parked.as_ref())
    }

    /// `None` when one is not parked, or not in memory.
    pub fn parked_in_memory(&self) -> Option<Vec<Arc<ParkedEntities>>> {
        let units = self.units.iter().map(|unit| match &unit.parked {
            Some(ParkedUnit::InMemory(parked)) => Some(parked.clone()),
            _ => None,
        });
        units.collect()
    }
    /// Of every unit, by its place in the level: what has to be read before it can come back.
    pub fn files_of_parked(&self) -> Vec<Option<Arc<UnitFile>>> {
        let parked = self.units.iter().map(|unit| unit.parked.as_ref());
        parked.map(|parked| parked?.file().cloned()).collect()
    }

    /// Of every unit, by its place in the level. When `others_join`, the files around each `PlayerStart` stay loaded, so
    /// that nobody waits for whoever begins there.
    pub fn list_needs(&self, world: &World, play_began: bool, others_join: bool) -> Vec<UnitNeed> {
        let viewers = find_viewers(world, play_began);
        let starts = if others_join {
            find_places::<PlayerStart>(world)
        } else {
            Vec::new()
        };
        let is_host = world.entities().is_host();
        let mut heavy = Vec::new();
        let mut coming = Vec::new();
        let pushing = if play_began {
            let mut unseen = find_unseen(world, &viewers);
            heavy = find_heavy_soon(world, &unseen);
            coming.append(&mut unseen.coming);
            find_pushing(world)
        } else {
            self.list_setting_out(world)
        };
        let [pushing, soon_pushing] =
            [PUSH_REACH_M, GROUND_LOAD_M].map(|reach_m| NearPlaces::new(&pushing, reach_m));
        let is_in = |unit: &Unit, distance_m: f64| {
            if play_began {
                let is_pushed = || unit.can_move() && pushing.are_near(&unit.bounds);
                unit.parked.is_none() || distance_m < unit.reach().in_m || is_pushed()
            } else {
                viewers.is_empty() || unit.begins_in_world(distance_m, is_host, &pushing)
            }
        };
        let on_ground = |unit: &&Rc<Unit>| {
            use Motion::{Falls, FindsWay, Walks};
            matches!(unit.motion, Falls | FindsWay | Walks)
        };
        for unit in self.units.iter().filter(on_ground) {
            let Some(place) = unit.things.first().map(|thing| thing.place) else {
                continue;
            };
            let distance_m = nearest_m(&unit.bounds, &viewers);
            let is_unseen =
                unit.motion == Motion::FindsWay && is_host && distance_m > unit.reach().out_m;
            if (unit.parked.is_some() || !play_began) && is_in(unit, distance_m) && !is_unseen {
                heavy.push(place);
            } else if unit.parked.is_some()
                && (distance_m < unit.loads_at_m().0 || soon_pushing.are_near(&unit.bounds))
            {
                coming.push(place);
            }
        }
        let ground = self.find_ground_under(&heavy, GROUND_REACH_M);
        coming.append(&mut heavy);
        let next_ground = self.find_ground_under(&coming, GROUND_LOAD_M);
        let need = |(index, unit): (usize, &Rc<Unit>)| {
            let distance_m = nearest_m(&unit.bounds_now(world), &viewers);
            let (load_m, unload_m) = unit.loads_at_m();
            if is_in(unit, distance_m) || ground[index] {
                UnitNeed::Now(unit.needs.clone())
            } else if distance_m < load_m
                || next_ground[index]
                || (unit.can_move() && soon_pushing.are_near(&unit.bounds))
                || nearest_m(&unit.bounds, &starts) < STILL.in_m
            {
                UnitNeed::Soon(unit.needs.clone())
            } else if distance_m < unload_m {
                UnitNeed::Kept
            } else {
                UnitNeed::None
            }
        };
        self.units.iter().enumerate().map(need).collect()
    }

    /// Where everything is that may push something from the first tick on. On other machines than the host's nothing does.
    fn list_setting_out(&self, world: &World) -> Vec<DVec3> {
        let is_host = world.entities().is_host();
        let units = self.units.iter();
        let units = units.filter(|unit| is_host && unit.motion == Motion::Driven);
        units
            .filter_map(|unit| Some(unit.things.first()?.place))
            .collect()
    }

    /// Takes out of the world whatever comes and goes.
    pub fn park_everything(&mut self, world: &mut World) {
        let units = self.units.iter().enumerate();
        let in_world = units.filter(|(_, unit)| unit.parked.is_none());
        let in_world: Vec<_> = in_world.map(|(index, _)| index).collect();
        self.park(world, &in_world, &mut LevelChange::default());
    }

    /// Of every unit, whether a play begins with it in the world.
    fn find_first_units(&self, world: &World) -> Vec<bool> {
        let viewers = find_viewers(world, false);
        let is_host = world.entities().is_host();
        let setting_out = NearPlaces::new(&self.list_setting_out(world), PUSH_REACH_M);
        let is_first = |unit: &Rc<Unit>| {
            viewers.is_empty()
                || unit.begins_in_world(nearest_m(&unit.bounds, &viewers), is_host, &setting_out)
        };
        self.units.iter().map(is_first).collect()
    }

    /// Whether a play begins with all of the level in the world, so that a file of its parts saves nothing.
    pub fn begins_whole(&self, world: &World) -> bool {
        self.find_first_units(world).into_iter().all(|it| it)
    }

    /// Everything is parked when a play begins, and what is near comes in at once.
    pub fn begin_play(&mut self, world: &mut World) -> LevelChange {
        for index in 0..self.units.len() {
            self.show_to_queries(world, index);
        }
        let bring_in_where =
            |level: &mut Self, world: &mut World, is_in: &dyn Fn(usize) -> bool| {
                for index in (0..level.units.len()).filter(|&index| is_in(index)) {
                    level.bring_in(world, index);
                }
            };
        let near = self.find_first_units(world);
        let can_move: Vec<_> = self.units.iter().map(|unit| unit.can_move()).collect();
        bring_in_where(self, world, &|index| near[index] && can_move[index]);
        world.sync_transforms();
        mark_unseen(world, &find_viewers(world, false));
        let carries = self.find_carrying_units(world);
        bring_in_where(self, world, &|index| {
            near[index] || (!can_move[index] && carries[index])
        });
        LevelChange {
            parked: self.parked().cloned().collect(),
            ..LevelChange::default()
        }
    }

    /// Brings in what is near and parks what is far and rests.
    pub fn follow_viewers(&mut self, world: &mut World, game_sec: f64) -> LevelChange {
        let mut change = LevelChange::default();
        self.bring_in_controlled(world, &mut change);
        let viewers = find_viewers(world, true);
        // Between two characters, or in a level without a camera, everything stays as it is.
        if !viewers.is_empty() {
            mark_unseen(world, &viewers);
            self.follow_moving(world, &viewers, game_sec, &mut change);
            self.follow_still(world, &viewers, &mut change);
            if let Some(physics) = world.resource_mut::<PhysicsWorld>() {
                physics.make_far_ahead(&viewers);
            }
        }
        change
    }

    /// The host of a multiplayer game can give a player something that is far from them.
    fn bring_in_controlled(&mut self, world: &mut World, change: &mut LevelChange) {
        for id in list_controlled(world) {
            let Some(entity) = world.entities().find_parked(id) else {
                continue;
            };
            let holds_it =
                |unit: &Rc<Unit>| unit.parked.as_ref().is_some_and(|it| it.holds(entity));
            if let Some(index) = self.units.iter().position(holds_it) {
                change.back.extend(self.bring_in(world, index));
            }
        }
    }

    /// What moves stays however far it is, as what happens in a game does not depend on who looks. On other machines
    /// than the host's it only shows what the host decides, and goes with the distance alone.
    fn follow_moving(
        &mut self,
        world: &mut World,
        viewers: &[DVec3],
        game_sec: f64,
        change: &mut LevelChange,
    ) {
        let is_host = world.entities().is_host();
        let pushing = NearPlaces::new(&find_pushing(world), PUSH_REACH_M);
        let mut resting = Vec::new();
        for index in 0..self.units.len() {
            let unit = &self.units[index];
            let Some(thing) = unit.things.first().filter(|_| unit.can_move()) else {
                continue;
            };
            let bounds = unit.bounds_now(world);
            let distance_m = nearest_m(&bounds, viewers);
            // It may be itself that pushes.
            let is_pushed = pushing.are_near(&bounds);
            if unit.parked.is_some() {
                if distance_m < unit.reach().in_m || is_pushed {
                    change.back.extend(self.bring_in(world, index));
                }
                continue;
            }
            let is_far = distance_m > unit.reach().out_m;
            let rests = is_far && !is_pushed && !has_moved(world, thing.root);
            let since_sec = rests.then(|| unit.rests_since_sec.unwrap_or(game_sec));
            let has_rested =
                since_sec.is_some_and(|since| game_sec - since >= unit.motion.rest_sec());
            if unit.motion == Motion::FindsWay && only_finds_its_way(world, thing.root) {
                continue;
            }
            let goes_by_distance = !is_host || unit.motion == Motion::Walks;
            if has_rested || (is_far && goes_by_distance) {
                resting.push(index);
            } else if unit.rests_since_sec != since_sec {
                Rc::make_mut(&mut self.units[index]).rests_since_sec = since_sec;
            }
        }
        // The others follow in the next ticks.
        resting.truncate(MOST_PARKED_IN_A_TICK);
        self.park(world, &resting, change);
    }

    fn follow_still(&mut self, world: &mut World, viewers: &[DVec3], change: &mut LevelChange) {
        let carries = self.find_carrying_units(world);
        let mut next_in: Option<(f64, usize)> = None;
        let mut far: Vec<(f64, usize)> = Vec::new();
        for index in 0..self.units.len() {
            let unit = &self.units[index];
            if unit.can_move() || unit.things.is_empty() {
                continue;
            }
            let distance_m = nearest_m(&unit.bounds, viewers);
            if unit.parked.is_none() {
                if distance_m > STILL.out_m && !carries[index] {
                    far.push((distance_m, index));
                }
            } else if distance_m < STILL.in_at_once_m || carries[index] {
                change.back.extend(self.bring_in(world, index));
            } else if distance_m < STILL.in_m && next_in.is_none_or(|(least, _)| distance_m < least)
            {
                next_in = Some((distance_m, index));
            }
        }
        if let Some((_, index)) = next_in {
            change.back.extend(self.bring_in(world, index));
        }
        // One a tick, as a cell costs time. The farthest first; of two as far, the first.
        let farthest = far.into_iter().reduce(|a, b| if b.0 > a.0 { b } else { a });
        let far: Vec<_> = farthest.into_iter().map(|(_, index)| index).collect();
        self.let_go_of_carried_away(world, &far);
        sections::time("streaming.park", || self.park(world, &far, change));
    }

    /// The still units near whatever falls or walks, so that nothing falls out of the level.
    fn find_carrying_units(&self, world: &World) -> Vec<bool> {
        self.find_ground_under(&find_heavy(world), GROUND_REACH_M)
    }

    /// The still units so near to one of the places.
    fn find_ground_under(&self, places: &[DVec3], reach_m: f64) -> Vec<bool> {
        let mut found = vec![false; self.units.len()];
        // `map_ground` has the first of it.
        let more_m = reach_m - GROUND_REACH_M;
        for place in places {
            for square in squares_over(*place - more_m, *place + more_m) {
                for &index in self.ground.get(&square).into_iter().flatten() {
                    found[index] = found[index]
                        || level_distance_m(&self.units[index].bounds, *place) <= reach_m;
                }
            }
        }
        found
    }

    /// What the game moved out of its cell goes by its own place from now on.
    fn let_go_of_carried_away(&mut self, world: &World, still_units: &[usize]) {
        for &index in still_units {
            let unit = &self.units[index];
            let place_now = |thing: &Thing| {
                let place = place_of(world, thing.root)?;
                (place.distance(thing.place) > CARRIED_AWAY_M).then_some(place)
            };
            let carried: Vec<_> = unit
                .things
                .iter()
                .filter(|it| place_now(it).is_some())
                .collect();
            if carried.is_empty() {
                continue;
            }
            let alone = |thing: &&Thing| Unit {
                things: Rc::new(vec![**thing]),
                bounds: Bounds::around(thing.place, 0.5),
                motion: Motion::Falls,
                rests_since_sec: None,
                needs: Rc::default(),
                parked: None,
                file: None,
            };
            let alone: Vec<_> = carried.iter().map(alone).collect();
            let stay = unit.things.iter().filter(|it| place_now(it).is_none());
            let stay = Rc::new(stay.copied().collect());
            Rc::make_mut(&mut self.units[index]).things = stay;
            self.units.extend(alone.into_iter().map(Rc::new));
        }
    }

    fn bring_in(&mut self, world: &mut World, index: usize) -> Option<Arc<ParkedEntities>> {
        let parked = self.units[index].parked.as_ref()?.read()?;
        Rc::make_mut(&mut self.units[index]).parked = None;
        if let Some(physics) = world.resource_mut::<PhysicsWorld>() {
            physics.remove_far_part(index as u32);
        }
        sections::time("streaming.bring_in", || world.unpark(&parked));
        Some(parked)
    }

    fn park(&mut self, world: &mut World, indices: &[usize], change: &mut LevelChange) {
        if indices.is_empty() {
            return;
        }
        let mut unit_of: FxHashMap<EntityId, usize> = FxHashMap::default();
        let mut entities = Vec::new();
        for &index in indices {
            let unit = Rc::make_mut(&mut self.units[index]);
            // Something that hangs under another thing now goes where that goes.
            let is_there = |thing: &Thing| {
                world.entities().is_alive(thing.root) && world.parent_of(thing.root).is_none()
            };
            if !unit.things.iter().all(is_there) {
                let there = unit.things.iter().copied().filter(is_there);
                unit.things = Rc::new(there.collect());
            }
            unit.bounds = unit.bounds_now(world);
            unit.rests_since_sec = None;
            if unit.can_move()
                && let Some(thing) = unit.things.first().copied()
                && let Some(place) = place_of(world, thing.root)
            {
                unit.things = Rc::new(vec![Thing { place, ..thing }]);
            }
            for thing in &*unit.things {
                unit_of.insert(thing.root, index);
                entities.push(thing.root);
            }
        }
        let mut of_units: BTreeMap<usize, Vec<EntityId>> = BTreeMap::new();
        // A parent comes before what hangs under it.
        for entity in world.with_descendants(&entities) {
            let above = world.parent_of(entity);
            let index = above.and_then(|above| unit_of.get(&above).copied());
            let index = index.unwrap_or_else(|| unit_of[&entity]);
            unit_of.insert(entity, index);
            of_units.entry(index).or_default().push(entity);
        }
        forget_last_tick(world, &unit_of);
        for (index, entities) in of_units {
            let parked = Arc::new(world.park(&entities));
            let unit = Rc::make_mut(&mut self.units[index]);
            if let Some(file) = &unit.file {
                let comparison = Comparison::start(index, parked.clone(), file.clone());
                change.to_compare.push(comparison);
            }
            unit.parked = Some(ParkedUnit::InMemory(parked.clone()));
            change.parked.push(ParkedUnit::InMemory(parked));
            self.show_to_queries(world, index);
        }
    }

    /// Rays go on to the still things of a parked unit.
    fn show_to_queries(&self, world: &mut World, index: usize) {
        let unit = &self.units[index];
        let parked = unit.parked.clone().filter(|_| !unit.can_move());
        if let (Some(parked), Some(physics)) = (parked, world.resource_mut::<PhysicsWorld>())
            && !physics.has_far_part(index as u32)
        {
            let bounds = [unit.bounds.min, unit.bounds.max];
            physics.add_far_part(index as u32, bounds, Arc::new(move || parked.read()));
        }
    }

    /// Lets go of what a file has too. Changes nothing that anyone sees.
    pub fn take_comparison(
        &mut self,
        world: &mut World,
        comparison: &Comparison,
    ) -> Option<Arc<ParkedEntities>> {
        let unit = Rc::make_mut(self.units.get_mut(comparison.unit)?);
        let is_as_compared = matches!(&unit.parked,
            Some(ParkedUnit::InMemory(now)) if Arc::ptr_eq(now, &comparison.parked));
        let (parked, values) = comparison.take().filter(|_| is_as_compared)?;
        unit.parked = Some(parked.clone());
        if let Some(physics) = world.resource_mut::<PhysicsWorld>() {
            physics.read_far_part_from(comparison.unit as u32, Arc::new(move || parked.read()));
        }
        Some(values)
    }

    /// Brings in the parked units that `is_wanted`, and returns which those were.
    pub fn bring_in_where(
        &mut self,
        world: &mut World,
        is_wanted: impl Fn(&World, &ParkedUnit) -> bool,
    ) -> Vec<usize> {
        let units = self.units.iter().enumerate();
        let wanted = units.filter(|(_, unit)| {
            let parked = unit.parked.as_ref();
            parked.is_some_and(|parked| is_wanted(world, parked))
        });
        let wanted: Vec<_> = wanted.map(|(index, _)| index).collect();
        // Held until each unit asks for its own.
        let of_wanted = wanted
            .iter()
            .filter_map(|&it| self.units[it].parked.as_ref());
        let files: Vec<_> = of_wanted.filter_map(ParkedUnit::file).collect();
        let _read: Vec<_> = files.par_iter().map(|file| file.read()).collect();
        for &index in &wanted {
            self.bring_in(world, index);
        }
        wanted
    }

    /// The units that `bring_in_where` named, unless the level is another one by now.
    pub fn park_again(&mut self, world: &mut World, mut units: Vec<usize>) -> Vec<Comparison> {
        units.retain(|&index| self.units.get(index).is_some_and(|it| it.parked.is_none()));
        let mut change = LevelChange::default();
        self.park(world, &units, &mut change);
        change.to_compare
    }
}

/// A level in the index of its file. An entity is its place among all of the scene, and after those the pieces of ground.
impl DividedLevel {
    /// `None` when a play cannot begin from a file. Every unit is parked when this is asked.
    pub fn describe(&self, world: &World) -> Option<(Json, Vec<EntityId>)> {
        let pieces: FxHashSet<_> = self.ground_pieces.iter().copied().collect();
        let entities = world.entities();
        let of_scene = entities.all_with_parked().into_iter();
        let of_scene =
            of_scene.filter(|it| !pieces.contains(it) && !world.is_spawned_at_runtime(*it));
        let all: Vec<_> = of_scene.chain(self.ground_pieces.iter().copied()).collect();
        // Whatever is always there is there before the ground is taken apart.
        if self.ground_pieces.iter().any(|&it| entities.is_alive(it)) {
            return None;
        }
        let place_of: FxHashMap<_, _> = all.iter().zip(0_u32..).collect();
        let units: Option<Vec<_>> = self.units.iter().map(|it| it.to_json(&place_of)).collect();
        let uuids = all.iter().map(|&it| entities.uuid_with_parked(it));
        let uuids: Option<Vec<_>> = uuids.map(|uuid| Some(uuid?.to_string())).collect();
        let index = json_object! {
            "entities": uuids?,
            "ground_pieces": self.ground_pieces.len(),
            "units": Json::Array(units?),
            "far_view": self.far_view.to_json()?,
        };
        Some((index, all))
    }

    /// `entities` are all of the index. Every unit is parked.
    pub fn from_file(file: &LevelFile, entities: &[(EntityId, Uuid)]) -> Result<Self> {
        let index = &*file.index();
        let units = index["units"]
            .elements()
            .iter()
            .zip(file.list_units(entities)?);
        let units: Vec<_> = units
            .map(|(unit, file)| Unit::read(unit, entities, file).map(Rc::new))
            .collect::<Result<_>>()?;
        let pieces = index["ground_pieces"].as_usize().unwrap_or(0);
        let pieces = entities.iter().rev().take(pieces).rev();
        Ok(Self {
            ground: Rc::new(map_ground(&units)),
            far_view: Rc::new(FarView::from_json(&index["far_view"])?),
            units,
            ground_pieces: Rc::new(pieces.map(|&(piece, _)| piece).collect()),
        })
    }

    /// The units that are as they were written need no memory from now on.
    pub fn take_file(&mut self, units: Vec<Arc<UnitFile>>, written: &[Arc<ParkedEntities>]) {
        for ((unit, file), written) in self.units.iter_mut().zip(units).zip(written) {
            let unit = Rc::make_mut(unit);
            if matches!(&unit.parked, Some(ParkedUnit::InMemory(it)) if Arc::ptr_eq(it, written)) {
                unit.parked = Some(ParkedUnit::InFile(file.clone(), None));
            }
            unit.file = Some(file);
        }
    }
}

impl Unit {
    fn to_json(&self, place_of: &FxHashMap<&EntityId, u32>) -> Option<Json> {
        let things = self.things.iter().map(|thing| {
            let place = numbers(thing.place.to_array());
            Some(json_object! { "root": *place_of.get(&thing.root)?, "place": place })
        });
        let things: Option<Vec<_>> = things.collect();
        let meshes = self.needs.collider_meshes.iter();
        let meshes = meshes.map(|(collider, motion, scale)| {
            json_object! {
                "collider": collider.to_json(FieldFilter::Exact),
                "motion": motion.name(),
                "scale": numbers(scale.to_array().map(f64::from)),
            }
        });
        Some(json_object! {
            "things": Json::Array(things?),
            "bounds": bounds_to_json(&self.bounds),
            "motion": self.motion.name(),
            "files": self.needs.files.iter().cloned().collect::<Vec<_>>(),
            "collider_meshes": Json::Array(meshes.collect()),
        })
    }

    fn read(json: &Json, entities: &[(EntityId, Uuid)], file: Arc<UnitFile>) -> Result<Self> {
        let thing = |json: &Json| {
            let root = json["root"].as_usize().and_then(|it| entities.get(it));
            let (root, _) = root.ok_or_else(|| Error::invalid("a unit names nobody"))?;
            Ok(Thing {
                root: *root,
                place: DVec3::from_array(read_numbers(&json["place"])?),
            })
        };
        let things: Vec<_> = json["things"]
            .elements()
            .iter()
            .map(thing)
            .collect::<Result<_>>()?;
        let mesh = |json: &Json| {
            let mut collider = Collider::default();
            collider.patch(&json["collider"], FieldFilter::Exact)?;
            let scale = read_numbers(&json["scale"])?.map(|it| it as f32);
            Ok((
                collider,
                read_enum(&json["motion"])?,
                Vec3::from_array(scale),
            ))
        };
        let meshes = json["collider_meshes"].elements().iter().map(mesh);
        Ok(Self {
            things: Rc::new(things),
            bounds: read_bounds(&json["bounds"])?,
            motion: read_enum(&json["motion"])?,
            rests_since_sec: None,
            needs: Rc::new(UnitNeeds {
                files: json["files"].texts().map(str::to_owned).collect(),
                collider_meshes: meshes.collect::<Result<_>>()?,
            }),
            parked: Some(ParkedUnit::InFile(file.clone(), None)),
            file: Some(file),
        })
    }
}

/// What the entities of a level are, collected to divide it.
struct Divider {
    /// By the index of each living entity: the entity at the top of what it hangs under.
    root_of: Vec<Option<EntityId>>,
    members: BTreeMap<EntityId, Vec<EntityId>>,
    needs: FxHashMap<EntityId, UnitNeeds>,
    /// What another thing has a link to. The game would lose it when it is parked.
    linked: FxHashSet<EntityId>,
}

impl Divider {
    fn new(world: &World) -> Self {
        let entities = world.entities();
        let mut root_of = vec![None; entities.slot_count()];
        let mut members: BTreeMap<EntityId, Vec<EntityId>> = BTreeMap::new();
        for entity in entities.all() {
            let mut root = entity;
            while let Some(above) = world.parent_of(root) {
                root = above;
            }
            root_of[entity.index as usize] = Some(root);
            members.entry(root).or_default().push(entity);
        }
        Self {
            root_of,
            members,
            needs: FxHashMap::default(),
            linked: FxHashSet::default(),
        }
    }

    fn read_entities(&mut self, world: &World) {
        for (&root, members) in &self.members {
            let needs = self.needs.entry(root).or_default();
            for &entity in members {
                let mut saved = world.entity_to_json(entity, FieldFilter::Saved);
                collect_paths(&saved, &mut needs.files);
                let collider = world.get::<Collider>(entity);
                let collider = collider.filter(|it| it.shape == ColliderShapeKind::Mesh);
                if let Some(collider) = collider
                    && let Some(place) = world.get::<GlobalTransform>(entity)
                {
                    let body = world.get::<RigidBody>(entity);
                    let motion = body.map_or(BodyMotionKind::Static, |body| body.motion_kind);
                    let shape = (collider.clone(), motion, place.scale);
                    needs.collider_meshes.push(shape);
                }
                visit_links(world, &mut saved["components"], |component, _, link| {
                    let uuid = link.as_str().and_then(parse_link);
                    let target = uuid.and_then(|uuid: Uuid| world.entities().find_by_uuid(uuid));
                    let target = target.and_then(|it| self.root_of[it.index as usize]);
                    if component != ChildOf::NAME
                        && let Some(target) = target.filter(|&target| target != root)
                    {
                        self.linked.insert(target);
                    }
                });
            }
        }
    }

    fn mark<T: Component>(&self, world: &World, marked: &mut FxHashSet<EntityId>) {
        let entities = world.query::<(EntityId, &T)>();
        let roots = entities
            .iter()
            .filter_map(|(it, _)| self.root_of[it.index as usize]);
        marked.extend(roots);
    }

    /// The things that are at one place and matter only near it.
    fn find_local_things(&self, world: &World) -> FxHashSet<EntityId> {
        let mut local = FxHashSet::default();
        macro_rules! mark {
            ($marked:ident: $($component:ty),*) => { $(self.mark::<$component>(world, &mut $marked);)* };
        }
        mark!(local: Mesh, Collider, CharacterMovement, PointLight, SpotLight, RectLight, Decal, ParticleEffect,
            AmbientSound);
        let mut everywhere = FxHashSet::default();
        mark!(everywhere: Player, PlayerStart, Camera, SequencePlayer, NavigationSurface,
            River, Sea, SeaShore, StillWater, Environment, DirectionalLight, SkyAtmosphere, SkyColors, Clouds, Fog,
            PostProcess, PostProcessVolume, ReflectionProbe);
        local.retain(|&root| {
            !everywhere.contains(&root)
                && !self.linked.contains(&root)
                && !world.is_spawned_at_runtime(root)
        });
        local
    }

    /// Of all things but the still ones.
    fn find_motions(&self, world: &World) -> FxHashMap<EntityId, Motion> {
        let mut motions = FxHashMap::default();
        for mover in world.list_movers() {
            let Some(root) = self.root_of[mover.index as usize] else {
                continue;
            };
            let motion = motions.entry(root).or_insert(Motion::Falls);
            if !falls(world, mover) {
                *motion = Motion::Driven;
            }
        }
        let mut walking = FxHashSet::default();
        self.mark::<CharacterMovement>(world, &mut walking);
        motions.extend(walking.into_iter().map(|root| (root, Motion::Walks)));
        let mut finding = FxHashSet::default();
        self.mark::<NavigationAgent>(world, &mut finding);
        for root in finding {
            motions
                .entry(root)
                .and_modify(|motion| *motion = Motion::FindsWay);
        }
        motions
    }

    fn make_level(
        mut self,
        world: &World,
        assets: &AssetManager,
        scene: &str,
    ) -> (DividedLevel, FarMeshOrder) {
        let local = self.find_local_things(world);
        let motions = self.find_motions(world);

        let mut measure = ThingMeasure::new(assets);
        let mut cells: BTreeMap<(i64, i64), Unit> = BTreeMap::new();
        let mut alone = Vec::new();
        for (&root, members) in &self.members {
            let motion = motions.get(&root).copied().unwrap_or_default();
            let can_move = motion != Motion::Still;
            if !local.contains(&root) {
                continue;
            }
            let Some(place) = place_of(world, root) else {
                continue;
            };
            // How long it stays goes by its size, so its light does not count.
            let bounds = if can_move {
                measure.measure_solid(world, place, members)
            } else {
                measure.measure(world, place, members)
            };
            let needs = self.needs.remove(&root).unwrap_or_default();
            let thing = Thing { root, place };
            let size = bounds.max - bounds.min;
            if can_move || size.x > CELL_M || size.z > CELL_M {
                alone.push(Unit {
                    things: Rc::new(vec![thing]),
                    bounds,
                    motion,
                    rests_since_sec: None,
                    needs: Rc::new(needs),
                    parked: None,
                    file: None,
                });
                continue;
            }
            let center = bounds.center();
            let cell = cells.entry((square_of(center.x), square_of(center.z)));
            let cell = cell.or_insert_with(|| Unit {
                things: Rc::default(),
                bounds,
                motion,
                rests_since_sec: None,
                needs: Rc::default(),
                parked: None,
                file: None,
            });
            Rc::make_mut(&mut cell.things).push(thing);
            Rc::make_mut(&mut cell.needs).join(needs);
            cell.bounds = cell.bounds.joined_with(bounds);
        }
        let units: Vec<_> = cells.into_values().chain(alone).map(Rc::new).collect();
        let mut far_view = FarViewMaker::new(world, assets, scene);
        for (index, unit) in units
            .iter()
            .enumerate()
            .filter(|(_, unit)| !unit.can_move())
        {
            let things = unit.things.iter().map(|thing| &self.members[&thing.root]);
            let entities: Vec<_> = things.flatten().copied().collect();
            far_view.add_unit(index, unit.bounds, &entities, &mut measure);
        }
        let (far_view, order) = far_view.finish();
        let level = DividedLevel {
            ground: Rc::new(map_ground(&units)),
            far_view: Rc::new(far_view),
            units,
            ground_pieces: Rc::default(),
        };
        (level, order)
    }
}

fn map_ground(units: &[Rc<Unit>]) -> FxHashMap<(i64, i64), Vec<usize>> {
    let mut ground: FxHashMap<_, Vec<usize>> = FxHashMap::default();
    for (index, unit) in units
        .iter()
        .enumerate()
        .filter(|(_, unit)| !unit.can_move())
    {
        let (min, max) = (
            unit.bounds.min - GROUND_REACH_M,
            unit.bounds.max + GROUND_REACH_M,
        );
        for x in square_of(min.x)..=square_of(max.x) {
            for z in square_of(min.z)..=square_of(max.z) {
                ground.entry((x, z)).or_default().push(index);
            }
        }
    }
    ground
}
