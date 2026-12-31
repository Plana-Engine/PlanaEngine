//! The navigation mesh of the world and its rebuild in the background.

use std::sync::{Arc, Mutex, OnceLock, PoisonError, Weak};

use log::warn;
use plana_core::background::{self, FreedInBackground};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::math::WorldPosition;
use plana_core::sections;
use plana_world::{Resource, write_key};

use super::cooked::CookedTiles;
use super::navigation_mesh::{
    Extent, Haste, KeptMesh, MeshArea, MeshBuild, NavigationMesh, NavigationMeshConfig,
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

/// Where a very large level has a mesh: only so near to some places.
#[derive(Clone, Debug, PartialEq)]
pub struct NavigationArea {
    pub around: Vec<WorldPosition>,
    pub reach_m: f64,
    /// Positions on the mesh are meters from here, wherever in the level the game begins.
    pub origin: WorldPosition,
}
impl NavigationArea {
    fn has_moved_from(&self, old: &Self) -> bool {
        let is_near_old = |place: &WorldPosition| {
            let mut old = old.around.iter();
            old.any(|old| old.distance_to(*place) <= AREA_STEP_M)
        };
        !self.around.iter().all(is_near_old)
    }

    fn on_mesh(&self, origin: WorldPosition) -> Extent {
        let around = self.around.iter();
        Extent::Near(MeshArea {
            around: around
                .map(|place| place.offset_from(origin).as_vec3())
                .collect(),
            reach_m: self.reach_m as f32,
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
    /// Whether the mesh is only where the game is played.
    pub(crate) fn has_area(&self) -> bool {
        self.area.is_some()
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

    /// `None`: the mesh covers the whole level.
    pub fn set_area(&mut self, area: Option<NavigationArea>) {
        self.area = area;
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
            cooked: self.cooked.take(),
            ..Self::default()
        };
    }
}
