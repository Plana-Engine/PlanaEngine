//! The navigation mesh of the world and its rebuild in the background.

use std::sync::{Arc, OnceLock};

use log::warn;
use plana_core::background::{self, FreedInBackground};
use plana_core::error::{ErrorCode, Result};
use plana_core::math::WorldPosition;
use plana_world::{Resource, write_key};

use super::cooked::CookedTiles;
use super::navigation_mesh::{
    Extent, Haste, MeshArea, MeshBuild, NavigationMesh, NavigationMeshConfig, ObstacleBox, Triangle,
};

write_key! {
    /// For this module alone.
    pub NavigationKey;
}
pub(crate) const NAVIGATION_WRITE: NavigationKey = NavigationKey(());

/// The world and its snapshots hold it.
type SharedMesh = Arc<FreedInBackground<NavigationMesh>>;

/// A mesh that another thread makes.
#[derive(Debug)]
struct Rebuild {
    origin: WorldPosition,
    mesh: OnceLock<Result<SharedMesh>>,
}

fn share(mesh: NavigationMesh) -> SharedMesh {
    Arc::new(mesh.into())
}

/// In a level with an area, how long until a rebuild counts. The work is done in the background well before.
const AREA_DELAY_SEC: f32 = 1.0;
/// The mesh follows whenever the area has moved so far.
const AREA_STEP_M: f64 = 16.0;

/// Where a very large level has a mesh: only so near to some places. All ground there has to be in the world.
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

/// A copy shares the mesh and a running rebuild; neither is changed in place.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NavigationKey)]
pub struct NavigationState {
    cooked: Option<CookedTiles>,
    rebuild: Option<Arc<Rebuild>>,
    /// Until the rebuild counts.
    delay_sec: f32,
    mesh: Option<SharedMesh>,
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
        self.mesh.as_deref().map(|mesh| &**mesh)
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
            Ok(mesh) => self.mesh = Some(share(mesh)),
            Err(error) => warn!("No navigation mesh: {error}"),
        }
    }

    pub fn update_obstacles(&mut self, boxes: Vec<ObstacleBox>) {
        let Some(mesh) = self
            .mesh
            .as_ref()
            .filter(|mesh| !mesh.has_obstacles(&boxes))
        else {
            return;
        };
        match mesh.with_obstacles(boxes) {
            Ok(changed) => {
                if changed.rebuilt_tile_count() != 0 {
                    self.mesh_version += 1;
                    self.urgent_version = self.mesh_version;
                }
                self.mesh = Some(share(changed));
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
            mesh: OnceLock::new(),
        });
        self.rebuild = Some(rebuild.clone());
        let previous = self.mesh.clone().filter(|_| origin == self.origin);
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
                previous: previous.as_deref().map(|mesh| &**mesh),
                cooked: cooked.as_ref(),
                extent,
                haste,
            };
            let mesh = build.run(&make_triangles());
            let boxes = previous.map_or_else(Vec::new, |mesh| mesh.obstacles().to_vec());
            let mesh = mesh.and_then(|mesh| {
                if boxes.is_empty() {
                    Ok(mesh)
                } else {
                    mesh.with_obstacles(boxes)
                }
            });
            let is_first = rebuild.mesh.set(mesh.map(share)).is_ok();
            debug_assert!(is_first);
        };
        match haste {
            Haste::GameWaits => rayon::spawn(work),
            Haste::BesideTheGame => background::spawn(work),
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
        match rebuild.mesh.wait() {
            Ok(mesh) => {
                let is_same = self.origin == rebuild.origin
                    && self
                        .mesh
                        .as_ref()
                        .is_some_and(|old| mesh.reuses_static_tiles_of(old));
                if is_same {
                    return;
                }
                self.mesh = Some(mesh.clone());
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
