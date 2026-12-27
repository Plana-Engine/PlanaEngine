//! The navigation mesh of the world and its rebuild in the background.

use std::sync::{Arc, OnceLock};

use log::warn;
use plana_core::error::{ErrorCode, Result};
use plana_core::math::WorldPosition;
use plana_world::{Resource, write_key};

use super::navigation_mesh::{NavigationMesh, NavigationMeshConfig, ObstacleBox, Reuse, Triangle};

write_key! {
    /// For this module alone.
    pub NavigationKey;
}
pub(crate) const NAVIGATION_WRITE: NavigationKey = NavigationKey(());

/// A mesh that another thread makes.
#[derive(Debug)]
struct Rebuild {
    origin: WorldPosition,
    mesh: OnceLock<Result<Arc<NavigationMesh>>>,
}

/// A copy shares the mesh and a running rebuild; neither is changed in place.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NavigationKey)]
pub struct NavigationState {
    cooked: Option<Arc<Vec<u8>>>,
    rebuild: Option<Arc<Rebuild>>,
    mesh: Option<Arc<NavigationMesh>>,
    origin: WorldPosition,
    mesh_version: u64,
    is_built: bool,
}

impl NavigationState {
    pub fn mesh(&self) -> Option<&NavigationMesh> {
        self.mesh.as_deref()
    }
    /// Positions on the mesh are meters from here.
    pub fn origin(&self) -> WorldPosition {
        self.origin
    }
    /// Another number whenever ways may have changed.
    pub fn mesh_version(&self) -> u64 {
        self.mesh_version
    }
    /// Whether the scene was looked at, also when nothing in it is walkable.
    pub fn is_built(&self) -> bool {
        self.is_built
    }

    /// The file of `NavigationMesh::cook` for the next `build`.
    pub fn set_cooked_tiles(&mut self, bytes: Vec<u8>) {
        self.cooked = Some(Arc::new(bytes));
    }

    pub fn build(&mut self, origin: WorldPosition, triangles: &[Triangle]) {
        let cooked = self.cooked.take();
        self.reset();
        self.is_built = true;
        self.origin = origin;
        if triangles.is_empty() {
            warn!("No navigation mesh: the scene has no static colliders");
            return;
        }
        let reuse = cooked
            .as_deref()
            .map_or(Reuse::Nothing, |bytes| Reuse::Cooked(bytes));
        match NavigationMesh::build(triangles, NavigationMeshConfig::default(), reuse) {
            Ok(mesh) => self.mesh = Some(Arc::new(mesh)),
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
                self.mesh_version += u64::from(changed.rebuilt_tile_count() != 0);
                self.mesh = Some(Arc::new(changed));
            }
            Err(error) => warn!("Navigation obstacle update failed: {error}"),
        }
    }

    pub fn begin_rebuild(&mut self, origin: WorldPosition, triangles: Vec<Triangle>) {
        let rebuild = Arc::new(Rebuild {
            origin,
            mesh: OnceLock::new(),
        });
        self.rebuild = Some(rebuild.clone());
        let previous = self.mesh.clone().filter(|_| origin == self.origin);
        rayon::spawn(move || {
            let reuse = previous.as_deref().map_or(Reuse::Nothing, Reuse::Mesh);
            let mesh = NavigationMesh::build(&triangles, NavigationMeshConfig::default(), reuse);
            let is_first = rebuild.mesh.set(mesh.map(Arc::new)).is_ok();
            debug_assert!(is_first);
        });
    }

    /// Waits for the rebuild that the tick before began, so that its result always arrives on the same tick.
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
                warn!("Navigation rebuild: {error}; the scene has no navigation mesh now");
                self.mesh = None;
            }
            Err(error) => {
                warn!("Navigation rebuild: {error}; the old navigation mesh stays");
                return;
            }
        }
        self.mesh_version += 1;
    }

    pub fn reset(&mut self) {
        *self = Self {
            mesh_version: self.mesh_version + 1,
            ..Self::default()
        };
    }
}
