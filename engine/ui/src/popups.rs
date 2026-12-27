//! Lists of buttons that a dropdown or a menu opens.

use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::Res;
use rustc_hash::FxHashMap;

use crate::components::{Button, Popup};
use crate::links::Links;
use crate::resources::FileOrder;

#[derive(plana_world::SystemParam)]
pub(crate) struct Popups<'w> {
    pub links: Links<'w>,
    pub buttons: Query<'w, (EntityId, &'static Button)>,
    lists: Query<'w, &'static Popup>,
    file_order: Res<'w, FileOrder>,
}

impl Popups<'_> {
    pub fn is_popup(&self, entity: EntityId) -> bool {
        self.lists.contains(entity)
    }

    /// The dropdown or menu whose list the button is in.
    pub fn owner_of(&self, button: EntityId) -> Option<EntityId> {
        let mut around = self.links.ancestry(button).skip(1);
        let popup = around.find(|at| self.lists.contains(*at))?;
        self.links.parent_of(popup)
    }

    /// The buttons in the list of `owner`.
    pub fn options_of(&self, owner: EntityId) -> Vec<EntityId> {
        let mut options = self.options_by_owner();
        options.remove(&owner).unwrap_or_default()
    }

    /// In the order they are shown in: by their row in a `UiList`, or by their place in the screen file.
    pub fn options_by_owner(&self) -> FxHashMap<EntityId, Vec<EntityId>> {
        let mut options: FxHashMap<EntityId, Vec<EntityId>> = FxHashMap::default();
        for (button, _) in &self.buttons {
            if let Some(owner) = self.owner_of(button) {
                options.entry(owner).or_default().push(button);
            }
        }
        for options in options.values_mut() {
            options.sort_by_cached_key(|option| {
                (
                    self.links.row_index(*option),
                    self.file_order.0.get(option).copied(),
                )
            });
        }
        options
    }
}
