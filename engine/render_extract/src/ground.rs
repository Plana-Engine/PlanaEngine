//! The ground that is drawn, for what grows and lies on it.

use std::collections::BTreeMap;
use std::sync::Arc;

use plana_asset::lease::LoadState;
use plana_asset::mesh::Mesh as MeshAsset;
use plana_asset::terrain::{GroundPoint, Terrain, is_terrain};
use plana_core::math::{DVec2, Vec2, Vec3, WorldPosition};
use plana_world::SystemParam;
use plana_world::changes::{EntityBlock, SeenChanges};
use plana_world::components::{GlobalTransform, GlobalVisibility, Mesh};
use plana_world::entity::EntityId;
use plana_world::query::Query;

use crate::frame::AssetAccess;

#[derive(SystemParam)]
pub(crate) struct GroundMeshes<'w> {
    meshes: Query<'w, (EntityId, &'static Mesh)>,
    places: Query<'w, &'static GlobalTransform>,
    visibilities: Query<'w, &'static GlobalVisibility>,
}

/// A mesh of a terrain in the world.
#[derive(Clone, Debug)]
pub(crate) struct GroundPiece {
    pub entity: EntityId,
    pub mesh: Arc<MeshAsset>,
    pub place: GlobalTransform,
    low: DVec2,
    high: DVec2,
}

impl PartialEq for GroundPiece {
    fn eq(&self, other: &Self) -> bool {
        self.entity == other.entity
            && Arc::ptr_eq(&self.mesh, &other.mesh)
            && self.place == other.place
    }
}

impl GroundPiece {
    fn new(entity: EntityId, mesh: Arc<MeshAsset>, place: GlobalTransform) -> Self {
        let header = &mesh.header;
        let (low, high) = (header.bounds_min, header.bounds_max);
        let corners = (0..8).map(|corner: usize| {
            let pick = |axis: usize| [low, high][corner >> axis & 1][axis];
            let corner = place.transform_point3(Vec3::new(pick(0), pick(1), pick(2)));
            DVec2::new(corner.x, corner.z)
        });
        let corners: Vec<DVec2> = corners.collect();
        let bound = |pick: fn(DVec2, DVec2) -> DVec2| {
            let corners = corners.iter().copied();
            corners.reduce(pick).unwrap_or_default()
        };
        let (low, high) = (bound(DVec2::min), bound(DVec2::max));
        Self {
            entity,
            mesh,
            place,
            low,
            high,
        }
    }

    pub fn is_over(&self, low: DVec2, high: DVec2) -> bool {
        self.low.cmple(high).all() && self.high.cmpge(low).all()
    }

    /// The highest ground at a place in the world, and how high that is there.
    pub fn top_at(&self, at: DVec2) -> Option<(f64, GroundPoint)> {
        if !self.is_over(at, at) {
            return None;
        }
        let place = &self.place;
        let level = WorldPosition::new(at.x, place.position.y, at.y);
        let inside = place.inverse_transform_point3(level);
        let points = self.mesh.ground_at(Vec2::new(inside.x, inside.z));
        let points = points.map(|point| {
            let above = place.transform_point3(Vec3::new(inside.x, point.height_m, inside.z));
            (above.y, point)
        });
        points.max_by(|a, b| a.0.total_cmp(&b.0))
    }
}

struct KnownTerrain {
    path: String,
    terrain: Terrain,
    place: GlobalTransform,
    /// How many of its meshes `Grounds::pieces` has.
    shown_count: usize,
}

/// Follows the meshes of the world that are ground.
#[derive(Default)]
pub(crate) struct Grounds {
    seen: SeenChanges,
    known: BTreeMap<EntityId, KnownTerrain>,
    pieces: Vec<GroundPiece>,
    /// Goes on with every change of the pieces.
    revision: u64,
}

impl Grounds {
    pub fn update(&mut self, world: &GroundMeshes, assets: &AssetAccess) {
        let sources = &[
            &world.meshes as _,
            &world.places as _,
            &world.visibilities as _,
        ];
        let changed = self.seen.take_changed(sources);
        let mut is_same = changed.is_empty();
        for block in changed {
            self.follow_block(world, assets, block);
        }
        for known in self.known.values_mut() {
            let is_unloaded =
                |mesh: &plana_asset::lease::Lease<MeshAsset>| mesh.state() == LoadState::Unloaded;
            if known.terrain.meshes.iter().any(is_unloaded) {
                known.terrain = load(assets, &known.path);
                is_same = false;
            }
            let loaded_count = known.terrain.loaded().count();
            is_same &= std::mem::replace(&mut known.shown_count, loaded_count) == loaded_count;
        }
        if is_same {
            return;
        }
        let mut pieces = Vec::new();
        for (entity, known) in &self.known {
            let loaded = known.terrain.loaded().cloned();
            pieces.extend(loaded.map(|mesh| GroundPiece::new(*entity, mesh, known.place.clone())));
        }
        if self.pieces != pieces {
            self.pieces = pieces;
            self.revision += 1;
        }
    }

    fn follow_block(&mut self, world: &GroundMeshes, assets: &AssetAccess, block: EntityBlock) {
        let is_in_block = |entity: &EntityId| block.indices().contains(&entity.index);
        let mut before = BTreeMap::new();
        let gone: Vec<EntityId> = self.known.keys().copied().filter(is_in_block).collect();
        for entity in gone {
            before.extend(self.known.remove(&entity).map(|known| (entity, known)));
        }
        for (entity, mesh) in world.meshes.iter_in(block) {
            let path = mesh.mesh_asset_path.as_deref();
            let Some(path) = path.filter(|path| is_terrain(path)) else {
                continue;
            };
            let is_shown = world.visibilities.get(entity).is_none_or(|it| it.visible);
            let Some(place) = world.places.get(entity).filter(|_| is_shown) else {
                continue;
            };
            let same = before.remove(&entity).filter(|known| known.path == path);
            let terrain = same.map_or_else(|| load(assets, path), |known| known.terrain);
            let known = KnownTerrain {
                path: path.to_owned(),
                terrain,
                place: place.clone(),
                shown_count: 0,
            };
            self.known.insert(entity, known);
        }
    }

    pub fn revision(&self) -> u64 {
        self.revision
    }

    /// Over a rectangle of the world, given by its lowest and highest X and Z.
    pub fn pieces_over(&self, low: DVec2, high: DVec2) -> impl Iterator<Item = &GroundPiece> {
        self.pieces
            .iter()
            .filter(move |piece| piece.is_over(low, high))
    }
}

fn load(assets: &AssetAccess, path: &str) -> Terrain {
    let terrain = Terrain::load(&assets.manager, path).unwrap_or_default();
    if assets.wait {
        terrain.wait();
    }
    terrain
}
