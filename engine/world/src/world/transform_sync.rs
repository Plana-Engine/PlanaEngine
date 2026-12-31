//! Computes where each entity is in the world, and whether it is shown, from its own values and its parents'.

use std::collections::BTreeSet;

use super::params::SrvMut;
use super::{Entities, MAX_PARENT_DEPTH, Service, WORLD_WRITE, World, WorldKey};
use crate::changes::{Changing, SeenChanges};
use crate::components::{
    BoneSocketRuntime, ChildOf, FollowLagRuntime, GlobalOutOfSight, GlobalTransform,
    GlobalVisibility, Transform, Visibility, VisibilityMode,
};
use crate::entity::EntityId;
use crate::query::Query;

#[derive(Clone, Copy, Default, PartialEq)]
enum Visit {
    /// Stands where the last sync placed it.
    #[default]
    Done,
    Waiting,
    Going,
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
    out_of_sight: Query<'w, &'static GlobalOutOfSight>,
    globals: Query<'w, &'static mut GlobalTransform>,
    shown: Query<'w, &'static mut GlobalVisibility>,
    cache: SrvMut<'w, TransformSyncCache>,
}

impl TransformSync<'_> {
    /// Places the parent first when this pass has not reached it yet.
    fn resolve(&mut self, entity: EntityId, local: &Transform, depth: u32) {
        self.cache.visits[entity.index as usize] = Visit::Going;
        let own = self
            .own_visibility
            .get(entity)
            .map_or(VisibilityMode::Inherited, |own| own.value);
        let is_seen = !self.out_of_sight.contains(entity);
        let mut visible = is_seen && own != VisibilityMode::Hidden;
        let mut global = GlobalTransform::of_root(local);
        if let Some((parent_global, parent_visible)) = self.place_parent(entity, depth) {
            global = parent_global.of_child(local, self.sockets.get(entity));
            if let Some(lag) = self.lags.get(entity) {
                global.position = global.position.translated(lag.behind_m);
            }
            if own == VisibilityMode::Inherited {
                visible = is_seen && parent_visible;
            }
        }
        if let Some(mut stored) = self.globals.get_mut(entity) {
            stored.set(global);
        }
        if let Some(mut stored) = self.shown.get_mut(entity) {
            stored.set(GlobalVisibility { visible });
        }
        self.cache.visits[entity.index as usize] = Visit::Done;
    }

    /// `None` for an entity that nothing places: without a parent, too deep, or in a circle of parents.
    fn place_parent(&mut self, entity: EntityId, depth: u32) -> Option<(GlobalTransform, bool)> {
        let link = self.parents.get(entity)?;
        if depth >= MAX_PARENT_DEPTH {
            return None;
        }
        let parent = self.entities.resolve(&link.parent)?;
        let (_, local) = self.locals.find(parent)?;
        match self.cache.visits[parent.index as usize] {
            Visit::Going => return None,
            Visit::Waiting => self.resolve(parent, local, depth + 1),
            Visit::Done => {}
        }
        Some((
            self.globals.get(parent)?.clone(),
            self.shown.get(parent)?.visible,
        ))
    }

    /// Those that changed, those that hang on them, and those whose parent did not live at the last sync.
    fn find_waiting(&mut self) {
        let sources: [&dyn Changing; 6] = [
            &self.locals,
            &self.parents,
            &self.sockets,
            &self.lags,
            &self.own_visibility,
            &self.out_of_sight,
        ];
        let cache = &mut *self.cache;
        let slots = self.entities.slot_count();
        cache.visits.resize(slots, Visit::Done);
        cache.parents.resize(slots, None);
        cache.children.resize_with(slots, Vec::new);
        for block in cache.seen.take_changed(&sources) {
            let indices = block.indices().filter(|&index| (index as usize) < slots);
            cache.waiting.extend(indices);
        }
        cache.waiting.extend(&cache.orphans);
        cache.waiting.retain(|&index| {
            let visit = &mut cache.visits[index as usize];
            std::mem::replace(visit, Visit::Waiting) != Visit::Waiting
        });
        let mut next = 0;
        while let Some(&index) = cache.waiting.get(next) {
            next += 1;
            for &child in &cache.children[index as usize] {
                let visit = &mut cache.visits[child as usize];
                if std::mem::replace(visit, Visit::Waiting) != Visit::Waiting {
                    cache.waiting.push(child);
                }
            }
        }
    }

    /// Notes on whom the entity in this slot hangs now.
    fn link(&mut self, index: u32, entity: Option<EntityId>) {
        let link = entity.and_then(|entity| self.parents.get(entity)?.parent);
        let parent = self.entities.resolve(&link);
        if link.is_some() && parent.is_none() {
            self.cache.orphans.insert(index);
        } else {
            self.cache.orphans.remove(&index);
        }
        self.cache.hang(index, parent.map(|parent| parent.index));
    }

    fn sync(&mut self) {
        self.find_waiting();
        let mut waiting = std::mem::take(&mut self.cache.waiting);
        self.entities.count_visits(waiting.len());
        let locals = self.locals.clone();
        for &index in &waiting {
            let entity = self.entities.living_at(index);
            self.link(index, entity);
            // The one before it may have placed it already, as its parent.
            let is_waiting = self.cache.visits[index as usize] == Visit::Waiting;
            match entity.and_then(|entity| locals.find(entity)) {
                Some((entity, local)) if is_waiting => self.resolve(entity, local, 0),
                _ => self.cache.visits[index as usize] = Visit::Done,
            }
        }
        waiting.clear();
        self.cache.waiting = waiting;
    }
}

/// Everything by the index of the entity's slot.
#[derive(Default)]
pub struct TransformSyncCache {
    /// How often each input had changed at the last sync; the same numbers mean that nothing has moved.
    revisions: Option<[u64; 6]>,
    seen: SeenChanges,
    /// Of the pass that runs now.
    visits: Vec<Visit>,
    waiting: Vec<u32>,
    parents: Vec<Option<u32>>,
    children: Vec<Vec<u32>>,
    /// Their parent is named but does not live.
    orphans: BTreeSet<u32>,
}

impl TransformSyncCache {
    fn hang(&mut self, child: u32, parent: Option<u32>) {
        let known = std::mem::replace(&mut self.parents[child as usize], parent);
        if known == parent {
            return;
        }
        if let Some(known) = known {
            self.children[known as usize].retain(|&other| other != child);
        }
        if let Some(parent) = parent {
            self.children[parent as usize].push(child);
        }
    }
}

impl Service for TransformSyncCache {
    const SERVICE_NAME: &'static str = "TransformSyncCache";
    type Key = WorldKey;
    fn after_restore(&mut self) {
        *self = Self::default();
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
        out_of_sight,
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
        out_of_sight.revision(),
    ];
    if sync.cache.revisions.replace(revisions) != Some(revisions) {
        sync.sync();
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
