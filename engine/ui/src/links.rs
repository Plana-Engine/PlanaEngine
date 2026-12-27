//! What an entity is part of.

use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiRowPlace};
use plana_world::components::{ChildOf, Name};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::{Entities, World};

use crate::components::UiListRuntime;
use crate::resources::UiRequestedAction;

/// The entity, its parent, and so on up to the root.
pub(crate) fn ancestry(world: &World, entity: EntityId) -> impl Iterator<Item = EntityId> {
    std::iter::successors(Some(entity), |at| world.parent_of(*at))
}

#[derive(plana_world::SystemParam)]
pub(crate) struct Links<'w> {
    pub entities: &'w Entities,
    parents: Query<'w, &'static ChildOf>,
    lists: Query<'w, &'static UiListRuntime>,
    names: Query<'w, &'static Name>,
}

impl Links<'_> {
    pub fn parent_of(&self, entity: EntityId) -> Option<EntityId> {
        self.entities.resolve(&self.parents.get(entity)?.parent)
    }

    /// The entity, its parent, and so on up to the root.
    pub fn ancestry(&self, entity: EntityId) -> impl Iterator<Item = EntityId> {
        std::iter::successors(Some(entity), |at| self.parent_of(*at))
    }

    pub fn is_within(&self, entity: EntityId, outer: EntityId) -> bool {
        self.ancestry(entity).any(|at| at == outer)
    }

    pub fn root_of(&self, entity: EntityId) -> EntityId {
        self.ancestry(entity).last().unwrap_or(entity)
    }

    pub fn list(&self, entity: EntityId) -> Option<&UiListRuntime> {
        self.lists.get(entity)
    }

    /// The list row that the entity is or is in, with its list.
    pub fn row_of(&self, entity: EntityId) -> Option<(EntityId, EntityId)> {
        self.ancestry(entity).find_map(|row| {
            let list = self.parent_of(row)?;
            self.lists.contains(list).then_some((row, list))
        })
    }

    /// Where the row of the entity stands among the rows of its list.
    pub fn row_index(&self, entity: EntityId) -> Option<usize> {
        let (row, list) = self.row_of(entity)?;
        let rows = &self.lists.get(list)?.rows;
        rows.iter()
            .position(|other| self.entities.resolve(&other.entity) == Some(row))
    }

    pub fn make_action(
        &self,
        control: EntityId,
        action: StringId,
        value: UiControlValue,
        text: String,
    ) -> UiRequestedAction {
        UiRequestedAction {
            action,
            value,
            text,
            row: self.row_place(control),
        }
    }

    /// The row of the control by the names that a game knows.
    fn row_place(&self, control: EntityId) -> Option<UiRowPlace> {
        let (_, list) = self.row_of(control)?;
        let row = &self.lists.get(list)?.rows[self.row_index(control)?];
        let name = self.names.get(list);
        Some(UiRowPlace {
            list: name.map_or_else(StringId::default, |name| StringId::new(&name.name)),
            item: row.item,
        })
    }
}
