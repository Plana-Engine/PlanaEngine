//! What input can reach now.

use plana_core::string_id::StringId;
use plana_world::entity::EntityId;
use rustc_hash::FxHashSet;

use crate::components::NodeRuntime;
use crate::resources::UiInputMode;

use super::Controls;

#[derive(Clone, Copy)]
pub(super) struct MenuScreen {
    /// Its place in `UiScreens`.
    pub(super) layer: usize,
    pub(super) cancel_action: Option<StringId>,
}

/// What input can reach.
#[derive(Default)]
pub(super) struct Targets {
    /// The highest screen that takes all input.
    pub(super) menu_screen: Option<MenuScreen>,
    pub(super) roots: FxHashSet<EntityId>,
    pub(super) buttons: FxHashSet<EntityId>,
    /// The dropdowns and menus that are open, each in the list of the one before.
    pub(super) open_popups: Vec<EntityId>,
}

impl Targets {
    pub(super) fn takes_navigation(&self) -> bool {
        self.menu_screen.is_some() || !self.open_popups.is_empty()
    }

    pub(super) fn popup_place(&self, owner: Option<EntityId>) -> Option<usize> {
        let owner = owner?;
        self.open_popups.iter().position(|open| *open == owner)
    }

    pub(super) fn find(ui: &mut Controls) -> Self {
        let mut targets = Self::default();
        targets.collect_reachable_buttons(ui);
        targets.follow_open_popups(ui);
        targets.keep_buttons_of_open_popups(ui);
        targets
    }

    fn collect_reachable_buttons(&mut self, ui: &Controls) {
        let layers = &ui.screens.layers;
        let menu = layers
            .iter()
            .rposition(|layer| layer.input_mode == UiInputMode::Menu);
        self.menu_screen = menu.map(|menu| MenuScreen {
            layer: menu,
            cancel_action: layers[menu].cancel_action,
        });
        let links = &ui.popups.links;
        let reached = &layers[menu.unwrap_or(0)..];
        let roots = reached.iter().flat_map(|layer| &layer.roots);
        self.roots = roots
            .filter_map(|root| links.entities.resolve(root))
            .collect();
        let buttons = ui.popups.buttons.iter().map(|(entity, _)| entity);
        self.buttons = buttons
            .filter(|button| self.roots.contains(&links.root_of(*button)))
            .collect();
    }

    fn follow_open_popups(&mut self, ui: &mut Controls) {
        let dropdowns = ui.dropdown_states.iter();
        let menus = ui.menu_states.iter();
        let mut opened: Vec<EntityId> = dropdowns
            .filter_map(|(entity, state)| state.open.then_some(entity))
            .chain(menus.filter_map(|(entity, state)| state.open.then_some(entity)))
            .collect();
        opened.sort_by_cached_key(|entity| ui.popups.links.ancestry(*entity).count());
        for owner in opened {
            let last = self.open_popups.last().copied();
            let continues = last.is_none() || ui.popups.owner_of(owner) == last;
            if continues && self.can_focus(ui, owner) {
                self.open_popups.push(owner);
            } else {
                ui.set_open(owner, false);
            }
        }
    }

    /// While a list is open, nothing outside of it reacts, except the other menus of a menu bar.
    fn keep_buttons_of_open_popups(&mut self, ui: &Controls) {
        let Some(outer) = self.open_popups.first() else {
            return;
        };
        let options = ui.popups.options_by_owner();
        let mut usable: FxHashSet<EntityId> = self.open_popups.iter().copied().collect();
        for owner in &self.open_popups {
            usable.extend(options.get(owner).into_iter().flatten());
        }
        if ui.is_menu(*outer) {
            let links = &ui.popups.links;
            let bar = links.parent_of(*outer);
            let menus = ui.menus.iter().map(|(menu, _)| menu);
            usable.extend(
                menus.filter(|menu| self.buttons.contains(menu) && links.parent_of(*menu) == bar),
            );
        }
        self.buttons = usable;
    }

    pub(super) fn can_focus(&self, ui: &Controls, button: EntityId) -> bool {
        self.buttons.contains(&button)
            && ui.is_enabled(button)
            && ui.node(button).is_some_and(NodeRuntime::is_visible)
    }
}
