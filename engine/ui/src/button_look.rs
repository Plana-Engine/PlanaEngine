//! Gives each button the panel and the text style of its state.

use plana_core::string_id::StringId;
use plana_world::components::ChildOf;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::Res;
use rustc_hash::FxHashMap;

use crate::components::{
    Button, Dropdown, InteractionRuntime, MenuRuntime, Panel, TabButton, Tabs, Text, TextInput,
    TextInputRuntime, TextRuntime, UiInteraction,
};
use crate::popups::Popups;
use crate::resources::InputFocus;
use crate::style::{UiButtonLook, UiButtonState, UiStyles};
use crate::values::UiTextArgs;

#[derive(plana_world::SystemParam)]
pub(crate) struct ButtonLooks<'w> {
    popups: Popups<'w>,
    interactions: Query<'w, &'static InteractionRuntime>,
    menus: Query<'w, &'static MenuRuntime>,
    tab_buttons: Query<'w, &'static TabButton>,
    tabs: Query<'w, &'static Tabs>,
    dropdowns: Query<'w, (EntityId, &'static Dropdown)>,
    fields: Query<'w, (&'static TextInput, Option<&'static TextInputRuntime>)>,
    focus: Res<'w, InputFocus>,
    styles: Res<'w, UiStyles>,
}

impl ButtonLooks<'_> {
    /// Whether the button stands for something open: its menu, or its page.
    fn is_open(&self, entity: EntityId) -> bool {
        if self.menus.get(entity).is_some_and(|menu| menu.open) {
            return true;
        }
        let Some(button) = self.tab_buttons.get(entity) else {
            return false;
        };
        let mut around = self.popups.links.ancestry(entity).skip(1);
        let tabs = around.find_map(|at| self.tabs.get(at));
        tabs.is_some_and(|tabs| tabs.selected == button.page)
    }

    fn state_of(&self, entity: EntityId, button: &Button) -> UiButtonState {
        if button.disabled {
            return UiButtonState::Disabled;
        }
        let interaction = self.interactions.get(entity).map(|state| state.value);
        let focused = self.popups.links.entities.resolve(&self.focus.focused);
        if interaction == Some(UiInteraction::Pressed) || self.is_open(entity) {
            UiButtonState::Pressed
        } else if interaction == Some(UiInteraction::Hovered) || focused == Some(entity) {
            UiButtonState::Hovered
        } else {
            UiButtonState::Normal
        }
    }

    fn look_of(&self, entity: EntityId) -> Option<UiButtonLook> {
        let (_, button) = self.popups.buttons.get(entity)?;
        let style = self.styles.buttons.get(&button.style)?;
        Some(style.look(self.state_of(entity, button)))
    }

    /// For a field that nothing is typed in.
    fn placeholder_style(&self, field: EntityId) -> Option<StringId> {
        let (input, state) = self.fields.get(field)?;
        if !input.text.is_empty() || state.is_some_and(|state| !state.composition.is_empty()) {
            return None;
        }
        let style = self.styles.text_inputs.get(&input.style)?;
        Some(style.placeholder).filter(|style| !style.is_empty())
    }

    /// The dropdown of each option that is chosen.
    fn chosen_options(&self) -> FxHashMap<EntityId, EntityId> {
        if self.dropdowns.is_empty() {
            return FxHashMap::default();
        }
        let options = self.popups.options_by_owner();
        let chosen = self.dropdowns.iter().filter_map(|(entity, dropdown)| {
            let option = options.get(&entity)?.get(dropdown.selected as usize)?;
            Some((*option, entity))
        });
        chosen.collect()
    }
}

type ShownTexts<'w> = Query<
    'w,
    (
        &'static mut Text,
        &'static mut TextRuntime,
        Option<&'static ChildOf>,
    ),
>;

/// Each dropdown with the text of its chosen option.
fn find_chosen_texts(
    looks: &ButtonLooks,
    texts: &ShownTexts,
) -> FxHashMap<EntityId, (StringId, UiTextArgs)> {
    let chosen = looks.chosen_options();
    if chosen.is_empty() {
        return FxHashMap::default();
    }
    let entities = looks.popups.links.entities;
    let found = texts.iter().filter_map(|(text, _, parent)| {
        let dropdown = chosen.get(&entities.resolve(&parent?.parent)?)?;
        Some((*dropdown, (text.key, text.args.clone())))
    });
    found.collect()
}

pub(crate) fn update_button_looks(
    looks: ButtonLooks,
    mut panels: Query<(EntityId, &mut Panel)>,
    mut texts: ShownTexts,
) {
    for (entity, panel) in &mut panels {
        if let Some(look) = looks.look_of(entity) {
            panel.style = look.panel;
        }
    }
    let chosen = find_chosen_texts(&looks, &texts);
    let entities = looks.popups.links.entities;
    for (text, shown, parent) in &mut texts {
        shown.style = text.style;
        let Some(parent) = parent.and_then(|parent| entities.resolve(&parent.parent)) else {
            continue;
        };
        if let Some(style) = looks.placeholder_style(parent) {
            shown.style = style;
        } else if text.style.is_empty()
            && let Some(look) = looks.look_of(parent)
        {
            shown.style = look.text;
        }
        if let Some((key, args)) = chosen.get(&parent)
            && (text.key != *key || text.args != *args)
        {
            text.key = *key;
            text.args.clone_from(args);
        }
    }
}
