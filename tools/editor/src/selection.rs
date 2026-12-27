//! The entities that the person picked.

use plana_platform::input::{KeyCode, KeySet};
use plana_world::entity::EntityId;
use plana_world::world::World;

/// What a click does to the selection.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SelectionChange {
    #[default]
    Replace,
    Toggle,
    Extend,
}

impl SelectionChange {
    pub fn of_keys(down: KeySet) -> Self {
        let is_down = |left, right| down.contains(left) || down.contains(right);
        if is_down(KeyCode::LeftControl, KeyCode::RightControl) {
            Self::Toggle
        } else if is_down(KeyCode::LeftShift, KeyCode::RightShift) {
            Self::Extend
        } else {
            Self::Replace
        }
    }
}

/// The newest entity is the active one: Details shows it and the gizmo stands on it.
#[derive(Clone, Debug, Default)]
pub struct Selection {
    entities: Vec<EntityId>,
    anchor: Option<EntityId>,
    pick_count: u64,
}

impl Selection {
    pub fn clear(&mut self) {
        self.entities.clear();
        self.anchor = None;
    }
    /// Selects only this entity.
    pub fn set(&mut self, entity: EntityId) {
        self.entities.clear();
        self.add(entity);
    }
    /// Selects it too, as the active one.
    pub fn add(&mut self, entity: EntityId) {
        self.entities.retain(|selected| *selected != entity);
        self.entities.push(entity);
        self.anchor = Some(entity);
        self.pick_count += 1;
    }
    pub fn toggle(&mut self, entity: EntityId) {
        if self.contains(entity) {
            self.entities.retain(|selected| *selected != entity);
        } else {
            self.add(entity);
        }
        self.anchor = Some(entity);
    }
    /// Selects these, the last as the active one. The next range begins where this one does.
    pub fn set_range(&mut self, range: Vec<EntityId>) {
        self.entities = range;
        self.pick_count += 1;
    }
    pub fn forget_dead(&mut self, world: &World) {
        self.entities
            .retain(|entity| world.entities().is_alive(*entity));
    }

    pub fn contains(&self, entity: EntityId) -> bool {
        self.entities.contains(&entity)
    }
    /// Where a range begins: the entity last picked by itself.
    pub fn anchor(&self) -> Option<EntityId> {
        self.anchor
    }
    /// Goes up when an entity is picked, not when one is left out or dies.
    pub fn pick_count(&self) -> u64 {
        self.pick_count
    }
    pub fn active(&self) -> Option<EntityId> {
        self.entities.last().copied()
    }
    /// Oldest first.
    pub fn all(&self) -> &[EntityId] {
        &self.entities
    }
    pub fn is_empty(&self) -> bool {
        self.entities.is_empty()
    }
    /// Without those under another selected one, which takes them along when it is moved, copied or deleted.
    pub fn list_topmost(&self, world: &World) -> Vec<EntityId> {
        let is_carried = |entity: EntityId| {
            let mut above = world.parent_of(entity);
            while let Some(parent) = above {
                if self.contains(parent) {
                    return true;
                }
                above = world.parent_of(parent);
            }
            false
        };
        let alive = self
            .entities
            .iter()
            .filter(|entity| world.entities().is_alive(**entity));
        alive
            .copied()
            .filter(|entity| !is_carried(*entity))
            .collect()
    }
}

/// Whether the entity is the ancestor or under it.
pub fn is_under(world: &World, entity: EntityId, ancestor: EntityId) -> bool {
    let mut next = Some(entity);
    while let Some(entity) = next {
        if entity == ancestor {
            return true;
        }
        next = world.parent_of(entity);
    }
    false
}
