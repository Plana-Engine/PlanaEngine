//! Moves the focus with the keys and the gamepad.

use plana_world::entity::EntityId;

use crate::components::{NodeArea, NodeRuntime, UiInteraction};
use crate::navigation::{MoveCause, find_farthest_behind, find_nearest, find_nearest_ahead};
use crate::resources::{UiDirection, UiRequestedAction};
use crate::scrolling::scroll_into_view;

use super::Focusing;
use super::press::PressedBy;

impl Focusing<'_> {
    /// The buttons that can have the focus, with where they are drawn.
    fn places(&self) -> impl Iterator<Item = (EntityId, &NodeRuntime, NodeArea)> {
        let buttons = self.ui.placed_buttons.iter();
        buttons
            .filter(|(entity, _)| self.can_focus(*entity))
            .map(|(entity, placed)| (entity, placed, placed.drawn_area()))
    }

    /// Those that are not scrolled or cut away.
    fn places_in_view(&self) -> impl Iterator<Item = (EntityId, NodeArea)> {
        self.places()
            .filter(|(_, placed, area)| placed.clip_area().overlaps(area))
            .map(|(entity, _, area)| (entity, area))
    }

    /// The top left one; a tab only when there is nothing else, because its page is what the player came for.
    fn find_first(&self, places: impl Iterator<Item = (EntityId, NodeArea)>) -> Option<EntityId> {
        let place = |(entity, area): &(EntityId, NodeArea)| {
            let is_tab = self.ui.tab_buttons.contains(*entity);
            (is_tab, area.min_pixels.y, area.min_pixels.x)
        };
        let first = places.min_by(|a, b| {
            let ((a_tab, a_y, a_x), (b_tab, b_y, b_x)) = (place(a), place(b));
            let by_place = a_y.total_cmp(&b_y).then(a_x.total_cmp(&b_x));
            a_tab.cmp(&b_tab).then(by_place)
        });
        first.map(|(entity, _)| entity)
    }

    /// Where a gamepad begins. The buttons of a menu may still have to fade in, and a bar over it is not the place to begin.
    fn find_first_of_menu(&self) -> Option<EntityId> {
        let layers = &self.ui.screens.layers;
        let menu = self.targets.menu_screen.map(|menu| &layers[menu.layer]);
        let links = &self.ui.popups.links;
        let is_in_menu = |button: EntityId| {
            let root = links.root_of(button);
            let mut roots = menu.into_iter().flat_map(|menu| &menu.roots);
            roots.any(|it| links.entities.resolve(it) == Some(root))
        };
        let mut buttons = self.targets.buttons.iter();
        let has_own = buttons.any(|button| {
            let is_shown = self.ui.node(*button).is_some_and(|placed| placed.shown);
            is_shown && self.ui.is_enabled(*button) && is_in_menu(*button)
        });
        let places = self.places_in_view();
        self.find_first(places.filter(|(button, _)| !has_own || is_in_menu(*button)))
    }

    /// Of what is scrolled away, only the rows of the list that the focus is in can be reached.
    fn find_neighbor(&self, from: EntityId, direction: UiDirection) -> Option<EntityId> {
        let start = self.ui.node(from)?.drawn_area();
        let scroller = self.ui.scroller_around(from);
        let others = self.places().filter(|(entity, placed, area)| {
            *entity != from
                && (placed.clip_area().overlaps(area)
                    || scroller.is_some() && self.ui.scroller_around(*entity) == scroller)
        });
        find_nearest_ahead(
            &start,
            direction,
            others.map(|(entity, _, area)| (entity, area)),
        )
    }

    /// From the last button of a list or of a group with one parent to its first.
    fn find_other_end(&self, from: EntityId, direction: UiDirection) -> Option<EntityId> {
        let links = &self.ui.popups.links;
        let group_of = |entity| match links.row_of(entity) {
            Some((_, list)) => Some(list),
            None => links.parent_of(entity),
        };
        let group = group_of(from)?;
        let start = self.ui.node(from)?.drawn_area();
        let members = self.places();
        let members = members.filter(|(entity, ..)| group_of(*entity) == Some(group));
        find_farthest_behind(
            &start,
            direction,
            members.map(|(entity, _, area)| (entity, area)),
        )
    }

    /// The chosen one, or the first when that cannot be focused.
    fn find_option_to_focus(&self, dropdown: EntityId) -> Option<EntityId> {
        let selected = self.ui.dropdowns.get(dropdown)?.selected as usize;
        let options = self.ui.popups.options_of(dropdown);
        let chosen = options.get(selected).copied();
        (chosen.into_iter().chain(options)).find(|option| self.can_focus(*option))
    }

    /// The focused button, after focus left a button that can no longer have it or moved into a dropdown that opened.
    fn update_focused(&mut self) -> Option<EntityId> {
        let focused = self.ui.focused();
        let takes_navigation = self.targets.takes_navigation();
        if let Some(dropdown) = self.open_dropdown().filter(|it| focused == Some(*it)) {
            let option = self.find_option_to_focus(dropdown)?;
            self.ui.set_focus(Some(option));
            return Some(option);
        }
        let kept = focused.filter(|focused| {
            self.can_focus(*focused) && (takes_navigation || self.ui.text_inputs.contains(*focused))
        });
        if kept.is_some() {
            return kept;
        }
        let has_lost_focus = self.ui.focus.focused.is_some();
        let next = if takes_navigation && self.ui.input.gamepad_in_use {
            self.find_gamepad_focus(has_lost_focus)
        } else {
            None
        };
        self.ui.set_focus(next);
        next
    }

    /// Goes on beside a button that disappeared, or where the mouse was.
    fn find_gamepad_focus(&self, has_lost_focus: bool) -> Option<EntityId> {
        let lost = self.ui.navigation.focused_area.filter(|_| has_lost_focus);
        if let Some(lost) = lost {
            return find_nearest(&lost, self.places_in_view());
        }
        let mut interactions = self.ui.interactions.iter();
        let hovered = interactions.find(|(entity, state)| {
            state.value == UiInteraction::Hovered && self.can_focus(*entity)
        });
        hovered.map(|(entity, _)| entity)
    }

    fn move_focus(
        &mut self,
        focused: Option<EntityId>,
        direction: UiDirection,
        cause: MoveCause,
    ) -> Option<EntityId> {
        let next = if let Some(focused) = focused {
            let neighbor = self.find_neighbor(focused, direction);
            // A held key stops at the end, so that the player does not run past it; so does the list of a dropdown.
            let turns_over = cause == MoveCause::Press && self.targets.open_popups.is_empty();
            neighbor.or_else(|| {
                let other_end = turns_over.then(|| self.find_other_end(focused, direction));
                other_end.flatten()
            })
        } else if let Some(dropdown) = self.open_dropdown() {
            self.find_option_to_focus(dropdown)
        } else if let Some(menu) = self.targets.open_popups.last() {
            let mut options = self.ui.popups.options_of(*menu).into_iter();
            options.find(|option| self.can_focus(*option))
        } else {
            // Going there scrolls to it.
            let in_view = self.find_first_of_menu();
            in_view
                .or_else(|| self.find_first(self.places().map(|(entity, _, area)| (entity, area))))
        };
        let Some(next) = next else {
            return focused;
        };
        let ui = &mut self.ui;
        ui.set_focus(Some(next));
        if let Some(scroller) = ui.scroller_around(next) {
            scroll_into_view(next, scroller, &ui.placed, &mut ui.scrolls, &ui.scale);
        }
        Some(next)
    }

    /// Returns whether there was something to leave.
    fn cancel(&mut self) -> bool {
        if let Some(inner) = self.targets.open_popups.last().copied() {
            self.close_popup(inner);
            self.ui.set_focus(Some(inner));
            return true;
        }
        let action = self.targets.menu_screen.and_then(|menu| menu.cancel_action);
        if let Some(action) = action {
            self.ui.result.actions.push(UiRequestedAction {
                action,
                ..UiRequestedAction::default()
            });
        }
        action.is_some()
    }

    /// The tab buttons of the innermost tabs around the focus, or of the first ones on the screen; in their order.
    fn find_tab_row(&self, focused: Option<EntityId>) -> Option<(EntityId, Vec<EntityId>)> {
        let links = &self.ui.popups.links;
        let tabs_around = |entity| {
            let mut around = links.ancestry(entity).skip(1);
            around.find(|at| self.ui.tabs.contains(*at))
        };
        let mut buttons: Vec<_> = self
            .places()
            .filter(|(entity, ..)| self.ui.tab_buttons.contains(*entity))
            .filter_map(|(entity, _, area)| Some((tabs_around(entity)?, entity, area.min_pixels)))
            .collect();
        buttons.sort_by(|(_, _, a), (_, _, b)| a.y.total_cmp(&b.y).then(a.x.total_cmp(&b.x)));
        let has_buttons = |tabs: &EntityId| buttons.iter().any(|(of, ..)| of == tabs);
        let around = focused.and_then(|focused| links.ancestry(focused).find(has_buttons));
        let tabs = around.or_else(|| buttons.first().map(|(of, ..)| *of))?;
        let row = buttons.iter().filter(|(of, ..)| *of == tabs);
        Some((tabs, row.map(|(_, entity, _)| *entity).collect()))
    }

    /// Returns whether another tab is shown now.
    fn turn_tab(&mut self, focused: Option<EntityId>) -> Option<()> {
        let input = &self.ui.input;
        let is_next = input.next_tab_pressed;
        if !is_next && !input.previous_tab_pressed {
            return None;
        }
        let (tabs, row) = self.find_tab_row(focused)?;
        let shown = self.ui.tabs.get(tabs)?.selected;
        let page_of = |button| self.ui.tab_buttons.get(button).map(|tab| tab.page);
        let place = row.iter().position(|at| page_of(*at) == Some(shown))?;
        let steps = if is_next { 1 } else { row.len() - 1 };
        let button = row[(place + steps) % row.len()];
        let page = page_of(button).filter(|page| *page != shown)?;
        self.select_tab(button, page);
        self.ui.play_click(button);
        // On a tab the focus goes along; from a page it goes into the next page, once that is laid out.
        let stood_on_tab = focused.is_some_and(|focused| row.contains(&focused));
        let is_in_page = focused.is_some_and(|it| self.ui.popups.links.is_within(it, tabs));
        if stood_on_tab {
            self.ui.set_focus(Some(button));
        } else if is_in_page {
            self.ui.set_focus(None);
        }
        Some(())
    }

    pub(super) fn navigate(&mut self) {
        let mut focused = self.update_focused();
        let is_editing = focused.is_some_and(|field| self.ui.is_editing(field));
        if is_editing {
            self.ui.navigation.forget_held();
            return;
        }
        if self.targets.takes_navigation() {
            focused = self.use_navigation(focused);
        } else {
            self.ui.navigation.forget_held();
        }
        self.ui.navigation.focused_area = focused
            .and_then(|focused| self.ui.node(focused))
            .map(NodeRuntime::drawn_area);
        if !self.ui.result.navigation_used {
            self.press_shortcut();
        }
    }

    /// Returns the button that is focused then.
    fn use_navigation(&mut self, mut focused: Option<EntityId>) -> Option<EntityId> {
        let ui = &mut self.ui;
        let asked = ui
            .navigation
            .follow_directions(&ui.input, ui.time.elapsed_sec);
        if self.turn_tab(focused).is_some() {
            self.ui.result.navigation_used = true;
            return focused;
        }
        self.scroll_without_pointer(focused);
        // What was not shown as focused before is not pressed.
        let confirmed = focused.filter(|_| self.ui.input.confirm_pressed);
        if let Some((direction, cause)) = asked {
            let is_slider_step =
                focused.is_some_and(|slider| self.ui.step_slider(slider, direction));
            if !is_slider_step {
                focused = self.move_focus(focused, direction, cause);
            }
            self.ui.result.navigation_used |= focused.is_some();
        } else if self.ui.input.gamepad_in_use && focused.is_none() {
            focused = self.find_first_of_menu();
            self.ui.set_focus(focused);
        }
        if confirmed.is_some()
            && let Some(focused) = focused
        {
            self.activate(focused, PressedBy::Focus);
            self.ui.result.navigation_used = true;
        }
        if self.ui.input.cancel_pressed && self.cancel() {
            self.ui.result.navigation_used = true;
        }
        focused
    }
}
