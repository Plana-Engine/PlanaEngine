//! What a pressed button does.

use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_world::entity::EntityId;

use super::Focusing;

/// Only what was pressed by the focus, which a shortcut counts as, gives the focus back to what opened its popup.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum PressedBy {
    Pointer,
    Focus,
}

impl Focusing<'_> {
    pub(super) fn select_tab(&mut self, button: EntityId, page: StringId) {
        let ui = &mut self.ui;
        let links = &ui.popups.links;
        let tabs = links
            .ancestry(button)
            .skip(1)
            .find(|at| ui.tabs.contains(*at));
        if let Some(tabs) = tabs.and_then(|tabs| ui.tabs.get_mut(tabs)) {
            tabs.selected = page;
        }
        ui.ask(button, UiControlValue::Pressed, page.text().to_owned());
    }

    /// Whether the button was an option of the open dropdown.
    fn choose_option(&mut self, button: EntityId, by: PressedBy) -> bool {
        let Some(owner) = self.open_dropdown() else {
            return false;
        };
        let options = self.ui.popups.options_of(owner);
        let Some(place) = options.iter().position(|option| *option == button) else {
            return false;
        };
        let selected = place as u32;
        if let Some(dropdown) = self.ui.dropdowns.get_mut(owner) {
            dropdown.selected = selected;
        }
        self.ui
            .ask(owner, UiControlValue::Option(selected), String::new());
        self.close_popup(owner);
        if by == PressedBy::Focus {
            self.ui.set_focus(Some(owner));
        }
        true
    }

    /// Does what a click on the button does.
    pub(super) fn activate(&mut self, button: EntityId, by: PressedBy) {
        let ui = &self.ui;
        if ui.sliders.contains(button)
            || ui.text_inputs.contains(button)
            || ui.splitters.contains(button)
        {
            return;
        }
        let is_dropdown = ui.dropdowns.contains(button);
        let is_in_menu = self.is_menu_open() && ui.popups.owner_of(button).is_some();
        let is_submenu = is_in_menu && ui.is_menu(button);
        if self.choose_option(button, by) {
            // The dropdown took it.
        } else if is_submenu {
            self.open_popup(button);
        } else if is_dropdown || self.ui.is_menu(button) {
            if self.ui.is_open(button) {
                self.close_popup(button);
            } else {
                self.open_popup(button);
            }
        } else if let Some(tab) = self.ui.tab_buttons.get(button) {
            self.select_tab(button, tab.page);
        } else if self.ui.key_buttons.contains(button) {
            self.ui.key_wait.button = self.ui.popups.links.entities.find_ref(button);
        } else {
            let checkbox = self.ui.checkboxes.get_mut(button);
            let value = checkbox.map_or(UiControlValue::Pressed, |checkbox| {
                checkbox.checked = !checkbox.checked;
                UiControlValue::Checked(checkbox.checked)
            });
            self.ui.ask(button, value, String::new());
        }
        if is_in_menu
            && !is_submenu
            && !is_dropdown
            && let Some(outer) = self.targets.open_popups.first().copied()
        {
            self.close_popups_from(0);
            if by == PressedBy::Focus {
                self.ui.set_focus(Some(outer));
            }
        }
        self.ui.play_click(button);
    }

    pub(super) fn press_shortcut(&mut self) {
        let pressed = &self.ui.input.pressed_actions;
        let shortcuts = self.ui.shortcuts.iter();
        let mut asked = shortcuts.filter(|(_, shortcut)| pressed.contains(&shortcut.action));
        let asked = asked.find(|(button, _)| self.can_focus(*button));
        if let Some((button, shortcut)) = asked {
            self.ui.result.shortcut_used = Some(shortcut.action);
            self.activate(button, PressedBy::Focus);
        }
    }
}
