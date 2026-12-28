//! Computes where each entity is in the world, and whether it is shown, from its own values and its parents'.

use super::params::SrvMut;
use super::{Entities, MAX_PARENT_DEPTH, Service, WORLD_WRITE, World, WorldKey};
use crate::components::{
    BoneSocketRuntime, ChildOf, FollowLagRuntime, GlobalTransform, GlobalVisibility, Transform,
    Visibility, VisibilityMode,
};
use crate::entity::EntityId;
use crate::query::Query;
use plana_core::error::Result;

#[derive(Clone, Copy, Default)]
enum Visit {
    #[default]
    Not,
    Going,
    Done,
}

#[derive(crate::SystemParam)]
#[system_param(key = WorldKey)]
pub struct TransformSync<'w> {
    entities: &'w Entities,
    locals: Query<'w, (EntityId, &'static Transform)>,
    parents: Query<'w, &'static ChildOf>,
    sockets: Query<'w, &'static BoneSocketRuntime>,
    lags: Query<'w, &'static FollowLagRuntime>,
    own_visibility: Query<'w, &'static Visibility>,
    globals: Query<'w, &'static mut GlobalTransform>,
    shown: Query<'w, &'static mut GlobalVisibility>,
    cache: SrvMut<'w, TransformSyncCache>,
}

impl TransformSync<'_> {
    /// Places the parent first when this pass has not reached it yet.
    fn resolve(&mut self, entity: EntityId, local: &Transform, depth: u32) {
        let index = entity.index as usize;
        if !matches!(self.cache.visits[index], Visit::Not) {
            return;
        }
        self.cache.visits[index] = Visit::Going;
        let own = self
            .own_visibility
            .get(entity)
            .map_or(VisibilityMode::Inherited, |own| own.value);
        let mut visible = own != VisibilityMode::Hidden;
        let mut global = GlobalTransform::of_root(local);
        if let Some((parent_global, parent_visible)) = self.place_parent(entity, depth) {
            global = parent_global.of_child(local, self.sockets.get(entity));
            if let Some(lag) = self.lags.get(entity) {
                global.position = global.position.translated(lag.behind_m);
            }
            if own == VisibilityMode::Inherited {
                visible = parent_visible;
            }
        }
        if let Some(stored) = self.globals.get_mut(entity) {
            *stored = global;
        }
        if let Some(stored) = self.shown.get_mut(entity) {
            stored.visible = visible;
        }
        self.cache.visits[index] = Visit::Done;
    }

    /// `None` for an entity that nothing places: without a parent, too deep, or in a circle of parents.
    fn place_parent(&mut self, entity: EntityId, depth: u32) -> Option<(GlobalTransform, bool)> {
        let link = self.parents.get(entity)?;
        if depth >= MAX_PARENT_DEPTH {
            return None;
        }
        let parent = self.entities.resolve(&link.parent)?;
        if matches!(self.cache.visits[parent.index as usize], Visit::Going) {
            return None;
        }
        let (_, local) = self.locals.find(parent)?;
        self.resolve(parent, local, depth + 1);
        Some((
            self.globals.get(parent)?.clone(),
            self.shown.get(parent)?.visible,
        ))
    }
}

#[derive(Default)]
pub struct TransformSyncCache {
    /// How often each input had changed at the last sync; the same numbers mean that nothing has moved.
    revisions: Option<[u64; 5]>,
    /// Of the pass that runs now, by the entity's index.
    visits: Vec<Visit>,
}
impl Service for TransformSyncCache {
    const SERVICE_NAME: &'static str = "TransformSyncCache";
    type Key = WorldKey;
    type Saved = ();
    fn capture(&self) -> Result<()> {
        Ok(())
    }
    fn restore(&mut self, (): &()) -> Result<()> {
        self.revisions = None;
        Ok(())
    }
}

pub fn sync_transforms(mut sync: TransformSync) {
    // Names every field, so that a new input does not compile until it is here.
    let TransformSync {
        entities: _,
        locals,
        parents,
        sockets,
        lags,
        own_visibility,
        globals: _,
        shown: _,
        cache: _,
    } = &sync;
    let revisions = [
        locals.revision(),
        parents.revision(),
        sockets.revision(),
        lags.revision(),
        own_visibility.revision(),
    ];
    if sync.cache.revisions.replace(revisions) == Some(revisions) {
        return;
    }
    sync.cache.visits.clear();
    sync.cache
        .visits
        .resize(sync.entities.slot_count(), Visit::Not);
    for (entity, local) in sync.locals.clone() {
        sync.resolve(entity, local, 0);
    }
}

/// Follows the cameras that the rigs moved.
pub fn sync_camera_transforms(sync: TransformSync) {
    sync_transforms(sync);
}

pub fn sync_animated_transforms(sync: TransformSync) {
    if !sync.sockets.is_empty() {
        sync_transforms(sync);
    }
}

impl World {
    pub fn sync_transforms(&mut self) {
        sync_transforms(self.split_with::<_, TransformSync>(&WORLD_WRITE));
    }

    pub(super) fn forget_synced_transforms(&mut self) {
        self.set_service(TransformSyncCache::default());
    }
}

impl World {
    /// Whether it is drawn; an entity without a Transform always is.
    pub fn is_shown(&self, entity: EntityId) -> bool {
        self.get::<GlobalVisibility>(entity)
            .is_none_or(|global| global.visible)
    }
}
