//! Keeps only the part of a large level in the world that is near the players and the camera. What is far is parked:
//! out of the world as it is, until someone comes near.
//!
//! What is parked follows from the world alone and never from how fast files load, so that a replay and a rewind play the
//! same.

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use plana_ai::navigation::components::NavigationSurface;
use plana_ai::navigation::navigation_state::NavigationArea;
use plana_asset::asset_manager::AssetManager;
use plana_asset::far_mesh::FarMeshOrder;
use plana_core::math::{DVec3, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, Reflect as _};
use plana_core::sections;
use plana_core::uuid::Uuid;
use plana_gameplay::player::Player;
use plana_gameplay::player_spawn::PlayerStart;
use plana_physics::character::CharacterMovement;
use plana_physics::components::{BodyMotionKind, Collider, ColliderShapeKind, RigidBody};
use plana_render_extract::{Fog, PostProcess, PostProcessVolume, SkyAtmosphere, SkyColors};
use plana_water::components::{River, Sea, SeaShore, StillWater};
use plana_world::components::{
    AmbientSound, Camera, ChildOf, Decal, DirectionalLight, Environment, GlobalTransform, Mesh,
    ParticleEffect, PointLight, RectLight, ReflectionProbe, Replicated, SequencePlayer, SpotLight,
};
use plana_world::entity::EntityId;
use plana_world::links::{parse_link, visit_links};
use plana_world::pool::Component;
use plana_world::weather::Weather;
use plana_world::world::{ParkedEntities, Resource, World};
use plana_world::world_systems::ActiveCamera;
use rustc_hash::{FxHashMap, FxHashSet};

use crate::entity_bounds::{Bounds, ThingMeasure};
use crate::far_view::{FarPicture, FarView, FarViewMaker};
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
/// Less than `STILL`, so that whatever moves has the ground around it.
const MOVING: Reach = Reach {
    in_at_once_m: 192.0,
    in_m: 192.0,
    out_m: 224.0,
};
/// What moves outside of these keeps the cells this near to it.
const GROUND_REACH_M: f64 = 32.0;
/// The files of a unit begin to load here, and are given back past the second distance.
const LOAD_M: f64 = 384.0;
const UNLOAD_M: f64 = 448.0;
/// NPCs find their way this near. All that touches the ground there is in the world.
const NAVIGATION_REACH_M: f64 = STILL.in_at_once_m - 16.0;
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
    parked: Option<Rc<ParkedEntities>>,
}

impl Unit {
    fn reach(&self) -> &'static Reach {
        if self.moves { &MOVING } else { &STILL }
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
    units: Vec<Unit>,
    /// The still units over each square of the ground.
    ground: Rc<FxHashMap<(i64, i64), Vec<usize>>>,
    far_view: Rc<FarView>,
}

/// What a tick took out of the world and brought back.
#[derive(Default)]
pub(crate) struct LevelChange {
    pub parked: Vec<Rc<ParkedEntities>>,
    pub back: Vec<Rc<ParkedEntities>>,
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

impl DividedLevel {
    /// Everything is in the world when this is asked. Also returns which meshes the far view of `scene` is made of.
    pub fn divide(world: &mut World, assets: &AssetManager, scene: &str) -> (Self, FarMeshOrder) {
        if count_things(world, assets) < FEWEST_THINGS {
            return Default::default();
        }
        take_ground_apart(world, assets);
        world.sync_transforms();
        let mut divider = Divider::new(world);
        divider.read_entities(world);
        divider.make_level(world, assets, scene)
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
    pub fn parked(&self) -> impl Iterator<Item = &Rc<ParkedEntities>> {
        self.units.iter().filter_map(|unit| unit.parked.as_ref())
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
        let need = |unit: &Unit| {
            let distance_m = nearest_m(&unit.bounds_now(world), &viewers);
            let reach = unit.reach();
            let is_in = if play_began {
                unit.parked.is_none() || distance_m < reach.in_m
            } else {
                distance_m <= reach.out_m || viewers.is_empty()
            };
            if is_in {
                UnitNeed::Now(unit.needs.clone())
            } else if distance_m < LOAD_M || nearest_m(&unit.bounds, &starts) < STILL.in_m {
                UnitNeed::Soon(unit.needs.clone())
            } else if distance_m < UNLOAD_M {
                UnitNeed::Kept
            } else {
                UnitNeed::None
            }
        };
        self.units.iter().map(need).collect()
    }

    /// Brings in what is near and parks what is far.
    pub fn follow_viewers(&mut self, world: &mut World, play_began: bool) -> LevelChange {
        let mut change = LevelChange::default();
        self.bring_in_controlled(world, &mut change);
        let viewers = find_viewers(world, play_began);
        // Between two characters, or in a level without a camera, everything stays as it is.
        if !viewers.is_empty() {
            self.follow_moving(world, &viewers, &mut change);
            self.follow_still(world, &viewers, play_began, &mut change);
        }
        change
    }

    /// The host of a multiplayer game can give a player something that is far from them.
    fn bring_in_controlled(&mut self, world: &mut World, change: &mut LevelChange) {
        for id in list_controlled(world) {
            let Some(entity) = world.entities().find_parked(id) else {
                continue;
            };
            let holds_it = |unit: &Unit| {
                let parked = unit.parked.as_ref();
                parked.is_some_and(|parked| parked.entities().any(|it| it == entity))
            };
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
            if unit.parked.is_some() && distance_m < MOVING.in_m {
                change.back.extend(self.bring_in(world, index));
            } else if unit.parked.is_none() && distance_m > MOVING.out_m {
                far.push(index);
            }
        }
        change.parked.extend(self.park(world, &far));
    }

    fn follow_still(
        &mut self,
        world: &mut World,
        viewers: &[DVec3],
        play_began: bool,
        change: &mut LevelChange,
    ) {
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
                if distance_m > STILL.out_m && !carries.contains(&index) {
                    far.push((distance_m, index));
                }
            } else if distance_m < STILL.in_at_once_m || carries.contains(&index) {
                change.back.extend(self.bring_in(world, index));
            } else if distance_m < STILL.in_m && next_in.is_none_or(|(least, _)| distance_m < least)
            {
                next_in = Some((distance_m, index));
            }
        }
        if let Some((_, index)) = next_in {
            change.back.extend(self.bring_in(world, index));
        }
        if play_began {
            // One a tick, as a cell costs time. The farthest first; of two as far, the first.
            let farthest = far.into_iter().reduce(|a, b| if b.0 > a.0 { b } else { a });
            far = farthest.into_iter().collect();
        }
        let far: Vec<_> = far.into_iter().map(|(_, index)| index).collect();
        self.let_go_of_carried_away(world, &far);
        change
            .parked
            .extend(sections::time("streaming.park", || self.park(world, &far)));
    }

    /// The still units near whatever moves, so that nothing falls out of the level.
    fn find_units_under_movers(&self, world: &World) -> FxHashSet<usize> {
        let characters = world.query::<(EntityId, &CharacterMovement)>();
        let characters = characters.iter().map(|(entity, _)| entity);
        let movers = world.list_movers().into_iter().chain(characters);
        let mut found = FxHashSet::default();
        for place in movers.filter_map(|entity| place_of(world, entity)) {
            let square = (square_of(place.x), square_of(place.z));
            for &index in self.ground.get(&square).into_iter().flatten() {
                if level_distance_m(&self.units[index].bounds, place) <= GROUND_REACH_M {
                    found.insert(index);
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
                bounds: Bounds::around(thing.place, 1.0),
                moves: true,
                needs: Rc::default(),
                parked: None,
            };
            let alone: Vec<_> = carried.iter().map(alone).collect();
            let stay = unit.things.iter().filter(|it| place_now(it).is_none());
            self.units[index].things = Rc::new(stay.copied().collect());
            self.units.extend(alone);
        }
    }

    fn bring_in(&mut self, world: &mut World, index: usize) -> Option<Rc<ParkedEntities>> {
        let parked = self.units[index].parked.take()?;
        sections::time("streaming.bring_in", || world.unpark(&parked));
        Some(parked)
    }

    fn park(&mut self, world: &mut World, indices: &[usize]) -> Vec<Rc<ParkedEntities>> {
        if indices.is_empty() {
            return Vec::new();
        }
        let mut unit_of: FxHashMap<EntityId, usize> = FxHashMap::default();
        let mut entities = Vec::new();
        for &index in indices {
            let unit = &mut self.units[index];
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
        let mut all_parked = Vec::new();
        for (index, entities) in of_units {
            let parked = Rc::new(world.park(&entities));
            all_parked.push(parked.clone());
            self.units[index].parked = Some(parked);
        }
        all_parked
    }

    /// Brings in the parked units that `is_wanted`, and returns which those were.
    pub fn bring_in_where(
        &mut self,
        world: &mut World,
        is_wanted: impl Fn(&World, &ParkedEntities) -> bool,
    ) -> Vec<usize> {
        let units = self.units.iter().enumerate();
        let wanted = units.filter(|(_, unit)| {
            let parked = unit.parked.as_ref();
            parked.is_some_and(|parked| is_wanted(world, parked))
        });
        let wanted: Vec<_> = wanted.map(|(index, _)| index).collect();
        for &index in &wanted {
            self.bring_in(world, index);
        }
        wanted
    }

    /// The units that `bring_in_where` named, unless the level is another one by now.
    pub fn park_again(&mut self, world: &mut World, mut units: Vec<usize>) {
        units.retain(|&index| self.units.get(index).is_some_and(|it| it.parked.is_none()));
        self.park(world, &units);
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
            River, Sea, SeaShore, StillWater, Weather, Environment, DirectionalLight, SkyAtmosphere, SkyColors, Fog,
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
            let bounds = measure.measure(world, place, members);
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
            });
            Rc::make_mut(&mut cell.things).push(thing);
            Rc::make_mut(&mut cell.needs).join(needs);
            cell.bounds = cell.bounds.joined_with(bounds);
        }
        let cell_count = cells.len();
        let units: Vec<_> = cells.into_values().chain(alone).collect();
        let mut far_view = FarViewMaker::new(world, assets, scene);
        for (index, unit) in units.iter().enumerate().filter(|(_, unit)| !unit.moves) {
            let things = unit.things.iter().map(|thing| &self.members[&thing.root]);
            let entities: Vec<_> = things.flatten().copied().collect();
            far_view.add_unit(index, unit.bounds, &entities, &mut measure);
        }
        let (far_view, order) = far_view.finish(|unit| unit >= cell_count);
        let level = DividedLevel {
            ground: Rc::new(map_ground(&units)),
            far_view: Rc::new(far_view),
            units,
        };
        (level, order)
    }
}

fn map_ground(units: &[Unit]) -> FxHashMap<(i64, i64), Vec<usize>> {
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
