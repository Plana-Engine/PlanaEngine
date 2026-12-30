//! Opens and closes the lists of dropdowns and menus.

use plana_world::entity::EntityId;

use crate::values::UiLength;

use super::Focusing;
use super::press::PressedBy;

impl Focusing<'_> {
    pub(super) fn close_popups_from(&mut self, first: usize) {
        for owner in self.targets.open_popups.drain(first..) {
            self.ui.set_open(owner, false);
        }
    }

    pub(super) fn close_popup(&mut self, owner: EntityId) {
        if let Some(place) = self.targets.popup_place(Some(owner)) {
            self.close_popups_from(place);
        }
    }

    pub(super) fn open_popup(&mut self, owner: EntityId) {
        let holder = self.ui.popups.owner_of(owner);
        let kept = self.targets.popup_place(holder).map_or(0, |at| at + 1);
        self.close_popups_from(kept);
        self.ui.set_open(owner, true);
        self.targets.open_popups.push(owner);
    }

    /// The innermost open list, when a dropdown opened it.
    pub(super) fn open_dropdown(&self) -> Option<EntityId> {
        let inner = self.targets.open_popups.last().copied();
        inner.filter(|owner| self.ui.dropdowns.contains(*owner))
    }

    pub(super) fn is_menu_open(&self) -> bool {
        let outer = self.targets.open_popups.first();
        outer.is_some_and(|outer| self.ui.is_menu(*outer))
    }

    /// The pointer crosses the rows beside an open submenu on its way into it.
    fn heads_for_submenu(&self, submenu_place: usize) -> bool {
        let ui = &self.ui;
        let Some(submenu) = self.targets.open_popups.get(submenu_place) else {
            return false;
        };
        let children = ui.tree.children(*submenu).iter();
        let popup = children
            .filter(|child| ui.popups.is_popup(**child))
            .find_map(|child| ui.node(*child));
        let (Some(popup), Some(pointer_pixels)) = (popup, ui.pointer.last_pixels) else {
            return false;
        };
        let moved = ui.pointer.moved_pixels;
        let toward = if pointer_pixels.x < popup.drawn_area().min_pixels.x {
            moved.x
        } else {
            -moved.x
        };
        toward > 0.0 && moved.y.abs() <= 2.0 * toward
    }

    pub(super) fn follow_pointer_through_menus(&mut self, pointed: EntityId) {
        if !self.is_menu_open() {
            return;
        }
        let holder = self.ui.popups.owner_of(pointed);
        let inside = self.targets.popup_place(holder);
        if inside.is_some_and(|inside| self.heads_for_submenu(inside + 1)) {
            return;
        }
        if self.ui.is_menu(pointed) {
            let links = &self.ui.popups.links;
            let outer = self.targets.open_popups[0];
            let is_beside = links.parent_of(pointed) == links.parent_of(outer);
            if !self.ui.is_open(pointed) && (inside.is_some() || is_beside) {
                self.open_popup(pointed);
            }
        } else if let Some(inside) = inside {
            self.close_popups_from(inside + 1);
        }
    }

    /// The right button takes the row as a click does and opens the menu that is meant for it.
    pub(super) fn open_row_menu(&mut self, pointed: Option<EntityId>) -> Option<()> {
        self.close_popups_from(0);
        let pointed = pointed.filter(|pointed| self.can_focus(*pointed))?;
        let pointer_pixels = self.ui.input.pointer_pixels?;
        let links = &self.ui.popups.links;
        let (row, _) = links.row_of(pointed)?;
        let (menu, region) = self.ui.menus.iter().find_map(|(entity, menu)| {
            let region = links.parent_of(entity)?;
            let is_meant = menu.at_pointer && links.is_within(pointed, region);
            is_meant.then_some((entity, region))
        })?;
        // A click takes the part of the row that can be dragged, wherever on the row it lands.
        let sources = &self.ui.drag_sources;
        let control = sources
            .iter()
            .find(|(source, _)| links.is_within(*source, row));
        let control = control.map_or(pointed, |(source, _)| source);
        self.ui.result.pointer_used = true;
        self.activate(control, PressedBy::Pointer);
        let pointer = self.ui.pointer_on(region, pointer_pixels);
        let scale = self.ui.scale.pixels_per_reference_pixel();
        let place = (pointer - self.ui.node(region)?.position_pixels) / scale;
        let node = self.ui.nodes.get_mut(menu)?;
        node.left = UiLength::Px(place.x);
        node.top = UiLength::Px(place.y);
        self.open_popup(menu);
        Some(())
    }
}
