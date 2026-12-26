//! Computes where each entity is in the world, and whether it is shown, from its own values and its parents'.

use super::params::SrvMut;
use super::{Entities, MAX_PARENT_DEPTH, Service, WORLD_WRITE, World, WorldKey};
use crate::components::{
    BoneSocketRuntime, ChildOf, FollowLagRuntime, GlobalTransform, GlobalVisibility, Transform, Visibility,
    VisibilityMode,
};
use crate::entity::EntityId;
use crate::error::Result;
use crate::view::{Comp, CompMut};

#[derive(Clone, Copy, Default)]
enum Visit {
    #[default]
    Not,
    Going,
    Done,
}

struct Sync<'w> {
    entities: &'w Entities,
    locals: Comp<'w, Transform>,
    parents: Comp<'w, ChildOf>,
    sockets: Comp<'w, BoneSocketRuntime>,
    lags: Comp<'w, FollowLagRuntime>,
    own_visibility: Comp<'w, Visibility>,
    globals: CompMut<'w, GlobalTransform>,
    shown: CompMut<'w, GlobalVisibility>,
    visits: Vec<Visit>,
}

impl Sync<'_> {
    /// Places the parent first when this pass has not reached it yet.
    fn resolve(&mut self, entity: EntityId, local: &Transform, depth: u32) {
        let index = entity.index as usize;
        if !matches!(self.visits[index], Visit::Not) {
            return;
        }
        self.visits[index] = Visit::Going;
        let own = self.own_visibility.get(entity).map_or(VisibilityMode::Inherited, |own| own.value);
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
        self.visits[index] = Visit::Done;
    }

    /// `None` for an entity that nothing places: without a parent, too deep, or in a circle of parents.
    fn place_parent(&mut self, entity: EntityId, depth: u32) -> Option<(GlobalTransform, bool)> {
        let link = self.parents.get(entity)?;
        if depth >= MAX_PARENT_DEPTH {
            return None;
        }
        let parent = self.entities.resolve(&link.parent)?;
        if matches!(self.visits[parent.index as usize], Visit::Going) {
            return None;
        }
        let local = self.locals.get(parent)?;
        self.resolve(parent, local, depth + 1);
        Some((self.globals.get(parent)?.clone(), self.shown.get(parent)?.visible))
    }
}

/// How often each input had changed at the last sync; the same numbers mean that nothing has moved.
#[derive(Default)]
pub struct TransformSyncCache(Option<[u64; 5]>);
impl Service for TransformSyncCache {
    const SERVICE_NAME: &'static str = "TransformSyncCache";
    type Key = WorldKey;
    type Saved = ();
    fn capture(&self) -> Result<()> {
        Ok(())
    }
    fn restore(&mut self, (): &()) -> Result<()> {
        self.0 = None;
        Ok(())
    }
}

pub(crate) type TransformAccess<'w> = (
    &'w Entities,
    Comp<'w, Transform>,
    Comp<'w, ChildOf>,
    Comp<'w, BoneSocketRuntime>,
    Comp<'w, FollowLagRuntime>,
    Comp<'w, Visibility>,
    CompMut<'w, GlobalTransform>,
    CompMut<'w, GlobalVisibility>,
    SrvMut<'w, TransformSyncCache>,
);

pub(crate) fn sync_transforms(access: TransformAccess) {
    let (entities, locals, parents, sockets, lags, own_visibility, globals, shown, mut cache) = access;
    let revisions = [
        locals.revision(),
        parents.revision(),
        sockets.revision(),
        lags.revision(),
        own_visibility.revision(),
    ];
    if cache.0.replace(revisions) == Some(revisions) {
        return;
    }
    let visits = vec![Visit::Not; entities.slot_count()];
    let mut sync = Sync { entities, locals, parents, sockets, lags, own_visibility, globals, shown, visits };
    for (entity, local) in locals.iter() {
        sync.resolve(entity, local, 0);
    }
}

pub(crate) fn sync_animated_transforms(access: TransformAccess) {
    if !access.3.is_empty() {
        sync_transforms(access);
    }
}

impl World {
    pub fn sync_transforms(&mut self) {
        sync_transforms(self.split_with::<_, TransformAccess>(&WORLD_WRITE));
    }

    pub(super) fn forget_synced_transforms(&mut self) {
        self.set_service(TransformSyncCache::default());
    }
}

impl World {
    /// Whether it is drawn; an entity without a Transform always is.
    pub fn is_shown(&self, entity: EntityId) -> bool {
        self.get::<GlobalVisibility>(entity).is_none_or(|global| global.visible)
    }
}
