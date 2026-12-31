//! Keeps only the part of a large level in the world that is near the players and the camera. What is far is parked:
//! out of the world as it is, until someone comes near.
//!
//! What is parked follows from the world alone and never from how fast files load, so that a replay and a rewind play the
//! same.

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;
use std::sync::Arc;

use plana_ai::navigation::components::NavigationSurface;
use plana_ai::navigation::navigation_state::NavigationArea;
use plana_asset::asset_manager::AssetManager;
use plana_asset::far_mesh::FarMeshOrder;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, NamedEnum as _, Reflect as _, read_enum};
use plana_core::sections;
use plana_core::uuid::Uuid;
use plana_gameplay::player::Player;
use plana_gameplay::player_spawn::PlayerStart;
use plana_physics::character::CharacterMovement;
use plana_physics::components::{BodyMotionKind, Collider, ColliderShapeKind, RigidBody};
use plana_physics::physics_world::PhysicsWorld;
use plana_render_extract::{Clouds, Fog, PostProcess, PostProcessVolume, SkyAtmosphere, SkyColors};
use plana_water::components::{River, Sea, SeaShore, StillWater};
use plana_world::components::{
    AmbientSound, Camera, ChildOf, Decal, DirectionalLight, Environment, GlobalTransform, Mesh,
    ParticleEffect, PointLight, PreviousGlobalTransformRuntime, RUNTIME_WRITE, RectLight,
    ReflectionProbe, Replicated, SequencePlayer, SpotLight,
};
use plana_world::entity::EntityId;
use plana_world::links::{parse_link, visit_links};
use plana_world::pool::Component;
use plana_world::world::{ParkedEntities, Resource, World};
use plana_world::world_systems::ActiveCamera;
use rayon::prelude::*;
use rustc_hash::{FxHashMap, FxHashSet};

use crate::entity_bounds::{Bounds, ThingMeasure};
use crate::far_view::file::{bounds_to_json, numbers, read_bounds, read_numbers};
use crate::far_view::{FarPicture, FarView, FarViewMaker};
use crate::level_file::{Comparison, LevelFile, ParkedUnit, UnitFile};
use crate::level_ground::{count_things, take_ground_apart};
use crate::scene_assets::collect_paths;

/// A level with fewer things costs little enough to stay whole.
const FEWEST_THINGS: usize = 10_000;
const CELL_M: f64 = 128.0;
/// A thing on the edge of a cell is in or out for a while, not in turns.
const STILL: Reach = Reach {
    in_at_once_m: 224.0,
    in_m: 256.0,
    out_m: 288.0,
};
pub(crate) const STILL_IN_M: f64 = STILL.in_at_once_m;
/// What moves goes once its longest side is as small as this many pixels of a picture 1080 pixels high.
const LEAST_SEEN_PX: f64 = 4.0;
/// Of 1 m, 1 m away, in that picture with a view of 60 degrees.
const PX_AT_1_M: f64 = 935.0;
/// So near, even the smallest is there.
const LEAST_OUT_M: f64 = 224.0;
/// It comes back this much nearer.
const IN_PER_OUT: f64 = 6.0 / 7.0;
/// What moves keeps the cells this near to it.
const GROUND_REACH_M: f64 = 32.0;
/// The files of the cells this near to it begin to load.
const GROUND_LOAD_M: f64 = 96.0;
/// The files of a unit begin to load here, and are given back past the second distance.
const LOAD_M: f64 = 384.0;
const UNLOAD_M: f64 = 448.0;
/// What moves can begin farther away: its files have this way to load.
const LOAD_AHEAD_M: f64 = LOAD_M - STILL.in_m;
/// NPCs find their way this near, a little farther than one of the size of a man is in the world.
const NAVIGATION_REACH_M: f64 = 448.0;
const NAVIGATION_ORIGIN_GRID_M: f64 = 1024.0;
/// A still thing that the game carried away leaves its cell.
const CARRIED_AWAY_M: f64 = 1.0;

#[expect(clippy::struct_field_names)]
struct Reach {
    /// Comes into the world in the tick that sees it this near.
    in_at_once_m: f64,
    /// Comes into the world, one unit a tick.
    in_m: f64,
    out_m: f64,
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

/// What comes and goes together: the still things of a cell, one still thing too large for a cell, or one that moves.
#[derive(Clone)]
struct Unit {
    things: Rc<Vec<Thing>>,
    /// Of a unit that moves, where it was when the level was divided or it was parked.
    bounds: Bounds,
    moves: bool,
    needs: Rc<UnitNeeds>,
    parked: Option<ParkedUnit>,
    /// As the play began with it; `None` when no file has it.
    file: Option<Arc<UnitFile>>,
}

impl Unit {
    fn reach(&self) -> Reach {
        if !self.moves {
            return STILL;
        }
        let longest_m = (self.bounds.max - self.bounds.min).max_element();
        let out_m = (longest_m * PX_AT_1_M / LEAST_SEEN_PX).max(LEAST_OUT_M);
        let in_m = out_m * IN_PER_OUT;
        Reach {
            in_at_once_m: in_m,
            in_m,
            out_m,
        }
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
            .filter(|_| self.moves && self.parked.is_none());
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
    /// Empty for a level that stays whole.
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

/// Where everything is that moves by itself.
fn find_movers(world: &World) -> Vec<DVec3> {
    let characters = world.query::<(EntityId, &CharacterMovement)>();
    let characters = characters.iter().map(|(entity, _)| entity);
    let movers = world.list_movers().into_iter().chain(characters);
    movers
        .filter_map(|entity| place_of(world, entity))
        .collect()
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

/// Where NPCs find their way in a level that is not whole. `None` while everything stays as it is.
pub(crate) fn find_navigation_area(
    world: &World,
    origin: WorldPosition,
    play_began: bool,
) -> Option<NavigationArea> {
    let places = find_viewers(world, play_began).into_iter();
    let around: Vec<_> = places
        .map(|place| WorldPosition::default() + place)
        .collect();
    (!around.is_empty()).then_some(NavigationArea {
        around,
        reach_m: NAVIGATION_REACH_M,
        origin,
    })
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
        if count_things(world, assets) < FEWEST_THINGS {
            return Default::default();
        }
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

    pub fn is_whole(&self) -> bool {
        self.units.is_empty()
    }
    /// Near the middle of the level, on a coarse grid, so that it stays when the level is edited. `None` for a level
    /// that stays whole.
    pub fn navigation_origin(&self) -> Option<WorldPosition> {
        let still = self.units.iter().filter(|unit| !unit.moves);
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
        let is_in = |unit: &Unit, distance_m: f64| {
            if play_began {
                unit.parked.is_none() || distance_m < unit.reach().in_m
            } else {
                distance_m <= unit.reach().out_m || viewers.is_empty()
            }
        };
        let mut movers = if play_began {
            find_movers(world)
        } else {
            Vec::new()
        };
        let mut coming = Vec::new();
        for unit in self.units.iter().filter(|unit| unit.moves) {
            let Some(place) = unit.things.first().map(|thing| thing.place) else {
                continue;
            };
            let distance_m = nearest_m(&unit.bounds, &viewers);
            if (unit.parked.is_some() || !play_began) && is_in(unit, distance_m) {
                movers.push(place);
            } else if unit.parked.is_some() && distance_m < unit.loads_at_m().0 {
                coming.push(place);
            }
        }
        let ground = self.find_ground_under(&movers, GROUND_REACH_M);
        coming.append(&mut movers);
        let next_ground = self.find_ground_under(&coming, GROUND_LOAD_M);
        let need = |(index, unit): (usize, &Rc<Unit>)| {
            let distance_m = nearest_m(&unit.bounds_now(world), &viewers);
            let (load_m, unload_m) = unit.loads_at_m();
            if is_in(unit, distance_m) || ground[index] {
                UnitNeed::Now(unit.needs.clone())
            } else if distance_m < load_m
                || next_ground[index]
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

    /// Takes out of the world whatever comes and goes.
    pub fn park_everything(&mut self, world: &mut World) {
        let units = self.units.iter().enumerate();
        let in_world = units.filter(|(_, unit)| unit.parked.is_none());
        let in_world: Vec<_> = in_world.map(|(index, _)| index).collect();
        self.park(world, &in_world, &mut LevelChange::default());
    }

    /// Everything is parked when a play begins, and what is near comes in at once.
    pub fn begin_play(&mut self, world: &mut World) -> LevelChange {
        for index in 0..self.units.len() {
            self.show_to_queries(world, index);
        }
        let viewers = find_viewers(world, false);
        let is_near = |unit: &Rc<Unit>| {
            viewers.is_empty() || nearest_m(&unit.bounds, &viewers) <= unit.reach().out_m
        };
        let bring_in_where =
            |level: &mut Self, world: &mut World, is_in: &dyn Fn(usize) -> bool| {
                for index in (0..level.units.len()).filter(|&index| is_in(index)) {
                    level.bring_in(world, index);
                }
            };
        let near: Vec<_> = self.units.iter().map(is_near).collect();
        let moves: Vec<_> = self.units.iter().map(|unit| unit.moves).collect();
        bring_in_where(self, world, &|index| near[index] && moves[index]);
        let carries = self.find_units_under_movers(world);
        bring_in_where(self, world, &|index| {
            near[index] || (!moves[index] && carries[index])
        });
        LevelChange {
            parked: self.parked().cloned().collect(),
            ..LevelChange::default()
        }
    }

    /// Brings in what is near and parks what is far.
    pub fn follow_viewers(&mut self, world: &mut World) -> LevelChange {
        let mut change = LevelChange::default();
        self.bring_in_controlled(world, &mut change);
        let viewers = find_viewers(world, true);
        // Between two characters, or in a level without a camera, everything stays as it is.
        if !viewers.is_empty() {
            self.follow_moving(world, &viewers, &mut change);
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

    fn follow_moving(&mut self, world: &mut World, viewers: &[DVec3], change: &mut LevelChange) {
        let mut far = Vec::new();
        for index in 0..self.units.len() {
            let unit = &self.units[index];
            if !unit.moves || unit.things.is_empty() {
                continue;
            }
            let distance_m = nearest_m(&unit.bounds_now(world), viewers);
            let reach = unit.reach();
            if unit.parked.is_some() && distance_m < reach.in_m {
                change.back.extend(self.bring_in(world, index));
            } else if unit.parked.is_none() && distance_m > reach.out_m {
                far.push(index);
            }
        }
        self.park(world, &far, change);
    }

    fn follow_still(&mut self, world: &mut World, viewers: &[DVec3], change: &mut LevelChange) {
        let carries = self.find_units_under_movers(world);
        let mut next_in: Option<(f64, usize)> = None;
        let mut far: Vec<(f64, usize)> = Vec::new();
        for index in 0..self.units.len() {
            let unit = &self.units[index];
            if unit.moves || unit.things.is_empty() {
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

    /// The still units near whatever moves, so that nothing falls out of the level.
    fn find_units_under_movers(&self, world: &World) -> Vec<bool> {
        self.find_ground_under(&find_movers(world), GROUND_REACH_M)
    }

    /// The still units so near to one of the places.
    fn find_ground_under(&self, places: &[DVec3], reach_m: f64) -> Vec<bool> {
        let mut found = vec![false; self.units.len()];
        // `map_ground` has the first of it.
        let more_m = reach_m - GROUND_REACH_M;
        for place in places {
            for x in square_of(place.x - more_m)..=square_of(place.x + more_m) {
                for z in square_of(place.z - more_m)..=square_of(place.z + more_m) {
                    for &index in self.ground.get(&(x, z)).into_iter().flatten() {
                        found[index] = found[index]
                            || level_distance_m(&self.units[index].bounds, *place) <= reach_m;
                    }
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
                moves: true,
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
            if unit.moves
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
        let parked = unit.parked.clone().filter(|_| !unit.moves);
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
            "moves": self.moves,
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
            moves: json["moves"].as_bool().unwrap_or(false),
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

    fn make_level(
        mut self,
        world: &World,
        assets: &AssetManager,
        scene: &str,
    ) -> (DividedLevel, FarMeshOrder) {
        let local = self.find_local_things(world);
        let mut moving = FxHashSet::default();
        self.mark::<CharacterMovement>(world, &mut moving);
        let movers = world.list_movers().into_iter();
        moving.extend(movers.filter_map(|it| self.root_of[it.index as usize]));

        let mut measure = ThingMeasure::new(assets);
        let mut cells: BTreeMap<(i64, i64), Unit> = BTreeMap::new();
        let mut alone = Vec::new();
        for (&root, members) in &self.members {
            let moves = moving.contains(&root);
            if !local.contains(&root) {
                continue;
            }
            let Some(place) = place_of(world, root) else {
                continue;
            };
            // How long it stays goes by its size, so its light does not count.
            let bounds = if moves {
                measure.measure_solid(world, place, members)
            } else {
                measure.measure(world, place, members)
            };
            let needs = self.needs.remove(&root).unwrap_or_default();
            let thing = Thing { root, place };
            let size = bounds.max - bounds.min;
            if moves || size.x > CELL_M || size.z > CELL_M {
                alone.push(Unit {
                    things: Rc::new(vec![thing]),
                    bounds,
                    moves,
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
                moves,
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
        for (index, unit) in units.iter().enumerate().filter(|(_, unit)| !unit.moves) {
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
    for (index, unit) in units.iter().enumerate().filter(|(_, unit)| !unit.moves) {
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
