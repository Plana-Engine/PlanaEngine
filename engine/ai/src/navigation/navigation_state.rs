//! The navigation mesh of the world and its rebuild in the background.

use std::f64::consts::PI;
use std::sync::{Arc, Mutex, OnceLock, PoisonError, Weak};

use log::warn;
use plana_core::background::{self, FreedInBackground};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::math::WorldPosition;
use plana_core::sections;
use plana_world::{Resource, write_key};

use super::cooked::CookedTiles;
use super::navigation_mesh::{
    Extent, Haste, KeptMesh, MAX_TILES, MeshArea, MeshBuild, NavigationMesh, NavigationMeshConfig,
    ObstacleBox, Triangle,
};

write_key! {
    /// For this module alone.
    pub NavigationKey;
}
pub(crate) const NAVIGATION_WRITE: NavigationKey = NavigationKey(());

type OpenMesh = Arc<FreedInBackground<NavigationMesh>>;

/// The mesh of the world. A copy holds only what it takes to make it again: a snapshot is rarely looked at, and each open
/// mesh takes many megabytes.
#[derive(Debug)]
struct WorldMesh {
    kept: Arc<KeptMesh>,
    opened: OnceLock<OpenMesh>,
    /// That of the original, while it lives.
    shared: Weak<FreedInBackground<NavigationMesh>>,
}

impl WorldMesh {
    fn new(mesh: NavigationMesh, cooked: Option<CookedTiles>) -> Self {
        Self {
            kept: Arc::new(KeptMesh::new(mesh.parts(), cooked)),
            opened: OnceLock::from(OpenMesh::new(mesh.into())),
            shared: Weak::new(),
        }
    }

    fn open(&self) -> &NavigationMesh {
        self.opened.get_or_init(|| {
            self.shared.upgrade().unwrap_or_else(|| {
                let mesh = self.kept.open();
                Arc::new(mesh.expect("these triangles made a mesh before").into())
            })
        })
    }
}

impl Clone for WorldMesh {
    fn clone(&self) -> Self {
        let opened = self.opened.get().map(Arc::downgrade);
        Self {
            kept: self.kept.clone(),
            opened: OnceLock::new(),
            shared: opened.unwrap_or_else(|| self.shared.clone()),
        }
    }
}

/// A mesh that another thread makes. Snapshots keep it as well.
#[derive(Debug)]
struct Rebuild {
    origin: WorldPosition,
    made: OnceLock<Result<WorldMesh>>,
    /// Until the world takes it.
    opened: Mutex<Option<OpenMesh>>,
}

impl Rebuild {
    fn finish(&self, made: Result<NavigationMesh>, cooked: Option<CookedTiles>) {
        let copy = made.map(|mesh| {
            let mesh = WorldMesh::new(mesh, cooked);
            let copy = mesh.clone();
            *self.opened.lock().unwrap_or_else(PoisonError::into_inner) = mesh.opened.into_inner();
            copy
        });
        let is_first = self.made.set(copy).is_ok();
        debug_assert!(is_first);
    }

    /// Waits for it.
    fn take(&self) -> std::result::Result<WorldMesh, &Error> {
        let mut mesh = self.made.wait().as_ref()?.clone();
        let mut opened = self.opened.lock().unwrap_or_else(PoisonError::into_inner);
        if let Some(opened) = opened.take() {
            mesh.opened = OnceLock::from(opened);
        }
        Ok(mesh)
    }
}

/// In a level with an area, how long until a rebuild counts. The work is done in the background well before.
const AREA_DELAY_SEC: f32 = 1.0;
/// The mesh follows whenever the area has moved so far.
const AREA_STEP_M: f64 = 16.0;

/// Around an agent far from the players. One who walks takes the mesh along.
pub const OUTPOST_REACH_M: f64 = 64.0;
/// Whoever finds no way out of that gets more of the mesh, up to this.
pub(crate) const MOST_OUTPOST_REACH_M: f64 = 256.0;
/// Some tiles have several floors.
const SHARE_OF_TILES: f64 = 0.75;
/// The mesh of a tick later must be done in time. Agents who wait for one get theirs in turns.
const MOST_WAITED_FOR_TILES: f64 = 12_000.0;

fn tiles_in(reach_m: f64) -> f64 {
    let tile_size_m = f64::from(NavigationMeshConfig::default().tile_size_m());
    PI * (reach_m / tile_size_m).powi(2)
}

/// A mesh around an agent far from the players.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Outpost {
    pub place: WorldPosition,
    pub reach_m: f64,
    /// It only finds its way there and goes on without a mesh.
    pub is_for_a_way: bool,
    /// By the version of the mesh. Who waits longest comes first, or those who walk on would keep the others waiting.
    pub last_way: Option<u64>,
}
impl Outpost {
    fn serves(&self, agent: &Self) -> bool {
        self.reach_m >= agent.reach_m && self.place.distance_to(agent.place) <= self.reach_m / 4.0
    }
}

/// Where a level has a mesh: only so near to some places.
#[derive(Clone, Debug, PartialEq)]
pub struct NavigationArea {
    /// With how far it reaches from there, seen from above.
    pub around: Vec<(WorldPosition, f64)>,
    /// Positions on the mesh are meters from here, wherever in the level the game begins.
    pub origin: WorldPosition,
}
impl NavigationArea {
    fn has_moved_from(&self, old: &Self) -> bool {
        let is_near_old = |(place, reach_m): &(WorldPosition, f64)| {
            let mut old = old.around.iter();
            old.any(|(old, old_reach_m)| {
                old_reach_m >= reach_m && old.distance_to(*place) <= AREA_STEP_M
            })
        };
        !self.around.iter().all(is_near_old)
    }

    /// Whether everything so near to the place is in it.
    fn covers(&self, place: WorldPosition, margin_m: f64) -> bool {
        let mut around = self.around.iter();
        around.any(|(center, reach_m)| {
            let offset = place.offset_from(*center);
            offset.x.hypot(offset.z) <= reach_m - margin_m
        })
    }

    fn on_mesh(&self, origin: WorldPosition) -> Extent {
        let around = self.around.iter();
        Extent::Near(MeshArea {
            around: around
                .map(|(place, reach_m)| (place.offset_from(origin).as_vec3(), *reach_m as f32))
                .collect(),
        })
    }
}

/// A copy shares a running rebuild and what the mesh is made of; neither is changed in place.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NavigationKey)]
pub struct NavigationState {
    cooked: Option<CookedTiles>,
    rebuild: Option<Arc<Rebuild>>,
    /// Until the rebuild counts.
    delay_sec: f32,
    mesh: Option<WorldMesh>,
    origin: WorldPosition,
    mesh_version: u64,
    /// The last one that did not only follow the area.
    urgent_version: u64,
    is_built: bool,
    area: Option<NavigationArea>,
    /// That of the mesh, or of the one that is being made.
    planned_area: Option<NavigationArea>,
    /// The places in the area that are there for agents far from the players.
    outposts: Vec<Outpost>,
    is_rebuild_asked: bool,
}

impl NavigationState {
    pub fn mesh(&self) -> Option<&NavigationMesh> {
        self.mesh.as_ref().map(WorldMesh::open)
    }
    /// Positions on the mesh are meters from here.
    pub fn origin(&self) -> WorldPosition {
        self.origin
    }
    /// Where a mesh of the level has to have its origin.
    pub(crate) fn fixed_origin(&self) -> Option<WorldPosition> {
        self.area.as_ref().map(|area| area.origin)
    }
    /// Another number whenever ways may have changed.
    pub fn mesh_version(&self) -> u64 {
        self.mesh_version
    }
    /// Whether since that version the mesh only followed its area, so that a new way is not urgent.
    pub(crate) fn is_still_good(&self, version: u64) -> bool {
        version >= self.urgent_version
    }
    /// Whether the mesh covers only an area, which follows the game.
    pub(crate) fn has_area(&self) -> bool {
        self.area.is_some()
    }
    /// Whether the mesh has no ground there, but will once its area has come so far.
    pub(crate) fn may_get_ground_at(&self, place: WorldPosition) -> bool {
        let on_mesh = place.offset_from(self.origin).as_vec3();
        let has_ground = self.mesh().is_some_and(|mesh| mesh.has_ground_at(on_mesh));
        let Some(area) = self.planned_area.as_ref().filter(|_| !has_ground) else {
            return false;
        };
        // A tile is in the area when its middle is.
        let tile_size_m = NavigationMeshConfig::default().tile_size_m();
        self.rebuild.is_some() || !area.covers(place, f64::from(tile_size_m))
    }
    /// Whether both can have ground and yet no mesh between them.
    pub(crate) fn may_have_gap_between(&self, from: WorldPosition, to: WorldPosition) -> bool {
        self.planned_area.as_ref().is_some_and(|area| {
            let mut around = area.around.iter();
            !around.any(|(center, reach_m)| {
                let is_in = |place: WorldPosition| {
                    let offset = place.offset_from(*center);
                    offset.x.hypot(offset.z) <= *reach_m
                };
                is_in(from) && is_in(to)
            })
        })
    }
    pub(crate) fn area(&self) -> Option<&NavigationArea> {
        self.area.as_ref()
    }
    /// Whether the scene was looked at, also when nothing in it is walkable.
    pub fn is_built(&self) -> bool {
        self.is_built
    }

    /// What is baked already of the level.
    pub fn set_cooked_tiles(&mut self, cooked: CookedTiles) {
        self.cooked = Some(cooked);
    }

    /// `None`: the mesh covers the whole level. An area also reaches around each of the agents, wherever they are.
    pub fn set_area(&mut self, area: Option<NavigationArea>, agents: &[Outpost]) {
        let Some(mut area) = area else {
            self.area = None;
            self.outposts.clear();
            return;
        };
        let mut outposts: Vec<Outpost> = Vec::new();
        let taken = area.around.iter().map(|(_, reach_m)| tiles_in(*reach_m));
        let mut left = MAX_TILES as f64 * SHARE_OF_TILES - taken.sum::<f64>();
        let mut left_for_ways = MOST_WAITED_FOR_TILES;
        let mut agents: Vec<&Outpost> = agents.iter().collect();
        agents.sort_by_key(|agent| agent.last_way);
        for agent in agents {
            let serves = |outpost: &&Outpost| outpost.serves(agent);
            if area.covers(agent.place, agent.reach_m) || outposts.iter().any(|it| serves(&it)) {
                continue;
            }
            let outpost = *self.outposts.iter().find(serves).unwrap_or(agent);
            let tiles = tiles_in(outpost.reach_m);
            if tiles > left || (agent.is_for_a_way && tiles > left_for_ways) {
                continue;
            }
            left -= tiles;
            if agent.is_for_a_way {
                left_for_ways -= tiles;
            }
            outposts.push(outpost);
        }
        area.around
            .extend(outposts.iter().map(|it| (it.place, it.reach_m)));
        self.outposts = outposts;
        self.area = Some(area);
    }

    pub(crate) fn ask_for_rebuild(&mut self) {
        self.is_rebuild_asked = true;
    }

    /// Whether a rebuild has to begin in this tick.
    pub(crate) fn takes_rebuild(&mut self) -> bool {
        // The one that runs may be from before the ground changed.
        if self.rebuild.is_some() {
            return false;
        }
        let has_moved = match (&self.area, &self.planned_area) {
            (Some(area), Some(planned)) => area.has_moved_from(planned),
            (area, planned) => area.is_some() != planned.is_some(),
        };
        std::mem::take(&mut self.is_rebuild_asked) || has_moved
    }

    /// Whether a rebuild around the players and agents began in this tick, which takes a good part of a frame.
    pub fn began_rebuild_in_this_tick(&self) -> bool {
        self.rebuild.is_some() && self.delay_sec >= AREA_DELAY_SEC
    }

    fn extent(&self, origin: WorldPosition) -> Extent {
        let area = self.area.as_ref();
        area.map_or(Extent::Everywhere, |area| area.on_mesh(origin))
    }

    pub fn build(&mut self, origin: WorldPosition, triangles: &[Triangle]) {
        self.reset();
        self.is_built = true;
        self.origin = origin;
        self.planned_area.clone_from(&self.area);
        if triangles.is_empty() {
            warn!("No navigation mesh: the scene has no static colliders");
            return;
        }
        let build = MeshBuild {
            config: NavigationMeshConfig::default(),
            previous: None,
            cooked: self.cooked.as_ref(),
            extent: self.extent(origin),
            haste: Haste::GameWaits,
        };
        match build.run(triangles) {
            Ok(mesh) => self.mesh = Some(WorldMesh::new(mesh, self.cooked.clone())),
            Err(error) => warn!("No navigation mesh: {error}"),
        }
    }

    pub fn update_obstacles(&mut self, boxes: Vec<ObstacleBox>) {
        let Some(mesh) = self.mesh().filter(|mesh| !mesh.has_obstacles(&boxes)) else {
            return;
        };
        match mesh.with_obstacles(boxes) {
            Ok(changed) => {
                if changed.rebuilt_tile_count() != 0 {
                    self.mesh_version += 1;
                    self.urgent_version = self.mesh_version;
                }
                self.mesh = Some(WorldMesh::new(changed, self.cooked.clone()));
            }
            Err(error) => warn!("Navigation obstacle update failed: {error}"),
        }
    }

    pub fn begin_rebuild(
        &mut self,
        origin: WorldPosition,
        make_triangles: impl FnOnce() -> Vec<Triangle> + Send + 'static,
    ) {
        let rebuild = Arc::new(Rebuild {
            origin,
            made: OnceLock::new(),
            opened: Mutex::new(None),
        });
        self.rebuild = Some(rebuild.clone());
        let previous = self.mesh().map(|mesh| mesh.parts().clone());
        let previous = previous.filter(|_| origin == self.origin);
        self.planned_area.clone_from(&self.area);
        let extent = self.extent(origin);
        let cooked = self.cooked.clone();
        let haste = if self.area.is_some() {
            self.delay_sec = AREA_DELAY_SEC;
            Haste::BesideTheGame
        } else {
            self.delay_sec = 0.0;
            Haste::GameWaits
        };
        let work = move || {
            let build = MeshBuild {
                config: NavigationMeshConfig::default(),
                previous: previous.as_deref(),
                cooked: cooked.as_ref(),
                extent,
                haste,
            };
            let mesh = build.run(&make_triangles());
            let boxes = previous.map_or_else(Vec::new, |parts| parts.obstacles().to_vec());
            let mesh = mesh.and_then(|mesh| {
                if boxes.is_empty() {
                    Ok(mesh)
                } else {
                    mesh.with_obstacles(boxes)
                }
            });
            if let Ok(mesh) = &mesh {
                mesh.find_islands();
            }
            rebuild.finish(mesh, cooked);
        };
        match haste {
            Haste::GameWaits => rayon::spawn(|| sections::time("navigation.build", work)),
            Haste::BesideTheGame => background::spawn("navigation.build", work),
        }
    }

    /// The rebuild always counts from the same tick on, however long it takes: from the next one, or with an area after a
    /// while.
    pub(crate) fn continue_rebuild(&mut self, delta_sec: f32) {
        if self.rebuild.is_some() {
            self.delay_sec -= delta_sec;
        }
        if self.delay_sec <= 0.0 {
            self.finish_rebuild();
        }
    }

    /// Waits for it.
    pub fn finish_rebuild(&mut self) {
        let Some(rebuild) = self.rebuild.take() else {
            return;
        };
        match sections::wait_for("navigation.wait_for_build", &["navigation.build"], || {
            rebuild.take()
        }) {
            Ok(mesh) => {
                let is_same = self.origin == rebuild.origin
                    && self
                        .mesh
                        .as_ref()
                        .is_some_and(|old| mesh.kept.has_static_tiles_of(&old.kept));
                if is_same {
                    return;
                }
                self.mesh = Some(mesh);
                self.origin = rebuild.origin;
            }
            Err(error) if error.code == ErrorCode::InvalidData => {
                // A player can be out at sea.
                if self.area.is_none() {
                    warn!("Navigation rebuild: {error}; the scene has no navigation mesh now");
                }
                self.mesh = None;
            }
            Err(error) => {
                warn!("Navigation rebuild: {error}; the old navigation mesh stays");
                return;
            }
        }
        self.mesh_version += 1;
        if self.area.is_none() {
            self.urgent_version = self.mesh_version;
        }
    }

    pub fn reset(&mut self) {
        let mesh_version = self.mesh_version + 1;
        *self = Self {
            mesh_version,
            urgent_version: mesh_version,
            area: self.area.take(),
            outposts: std::mem::take(&mut self.outposts),
            cooked: self.cooked.take(),
            ..Self::default()
        };
    }
}
