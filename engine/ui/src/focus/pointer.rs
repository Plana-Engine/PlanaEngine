//! Presses, drags and drops with the pointer.

use plana_core::math::Vec2;
use plana_core::ui_control::UiControlValue;
use plana_world::entity::EntityId;

use super::press::PressedBy;
use super::{Focusing, find_topmost};

impl Focusing<'_> {
    pub(super) fn find_pointed(&self) -> Option<EntityId> {
        let pointer_pixels = self.ui.input.pointer_pixels?;
        find_topmost(self.ui.placed_buttons.iter().filter(|(entity, placed)| {
            placed.is_under(pointer_pixels) && self.targets.buttons.contains(entity)
        }))
    }

    fn drop_on_target(&mut self, held: EntityId) {
        let ui = &self.ui;
        let Some(pointer_pixels) = ui.input.pointer_pixels else {
            return;
        };
        let under = ui.drop_targets.iter().filter(|(entity, _, placed)| {
            placed.is_under(pointer_pixels) && self.is_reachable(*entity)
        });
        let target = find_topmost(under.map(|(entity, _, placed)| (entity, placed)));
        if let Some((entity, target, _)) = target.and_then(|target| ui.drop_targets.get(target))
            && let Some((_, source)) = ui.drag_sources.get(held)
        {
            let (action, payload) = (target.action, source.payload.clone());
            self.ui
                .ask_action(entity, action, UiControlValue::Pressed, payload);
        }
    }

    /// Returns the button that the press holds.
    fn press_pointer(&mut self, pointed: Option<EntityId>) -> Option<EntityId> {
        self.ui.set_focus(None);
        self.ui.result.pointer_used = pointed.is_some() || !self.targets.open_popups.is_empty();
        let Some(pointed) = pointed else {
            self.close_popups_from(0);
            return None;
        };
        let pointer_pixels = self.ui.input.pointer_pixels?;
        if !self.can_focus(pointed) {
            return None;
        }
        if self.ui.text_inputs.contains(pointed) {
            self.ui.set_focus(Some(pointed));
        }
        self.ui.start_hold(pointed, pointer_pixels);
        if self.ui.is_menu(pointed) {
            self.activate(pointed, PressedBy::Pointer);
        }
        Some(pointed)
    }

    fn release_pointer(&mut self, held: EntityId, pointed: Option<EntityId>) {
        let was_dragged = self.ui.stop_hold(held);
        if was_dragged {
            self.drop_on_target(held);
        }
        if self.ui.is_menu(held) {
            // The press opened the menu; letting go over one of its rows picks that row.
            if let Some(pointed) = pointed
                && pointed != held
                && self.can_focus(pointed)
                && self.ui.popups.owner_of(pointed).is_some()
            {
                self.activate(pointed, PressedBy::Pointer);
            }
        } else if pointed == Some(held) && !was_dragged {
            self.activate(held, PressedBy::Pointer);
        }
    }

    /// Returns the button that is still held after this frame's pointer input.
    pub(super) fn follow_pointer(
        &mut self,
        mut held: Option<EntityId>,
        pointed: Option<EntityId>,
    ) -> Option<EntityId> {
        if self.ui.input.menu_pressed && held.is_none() {
            self.open_row_menu(pointed);
        } else if self.ui.input.pointer_pressed {
            held = self.press_pointer(pointed);
        } else if let Some(pointed) = pointed
            && self.ui.pointer.moved_pixels != Vec2::ZERO
        {
            // A pointer at rest leaves the menus to the keys.
            self.follow_pointer_through_menus(pointed);
        }
        let held = held?;
        self.ui.result.pointer_used = true;
        if self.ui.input.cancel_pressed && self.ui.stop_hold(held) {
            self.ui.result.navigation_used = true;
            return None;
        }
        if let Some(pointer_pixels) = self.ui.input.pointer_pixels {
            self.ui.follow_hold(held, pointer_pixels);
        }
        let input = &self.ui.input;
        let is_down = input.pointer_down && !input.pointer_released;
        // A tap that began and ended in this frame shows as pressed for the frame, so whoever looks at it sees it.
        let stays_held = is_down || input.pointer_pressed;
        if input.pointer_released {
            self.release_pointer(held, pointed);
        } else if !input.pointer_down {
            self.ui.stop_hold(held);
        }
        stays_held.then_some(held)
    }
}
