//! What the pointer, the keys and the gamepad do to buttons and controls.

mod holds;
mod navigate;
mod open_popups;
mod pointer;
mod press;
mod scroll;
mod targets;

use plana_core::input::{KeyCode, PointerShape};
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_world::Resource;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::{Query, With};
use plana_world::world::params::{Res, ResMut};

use crate::UiKey;
use crate::components::{
    Button, ButtonShortcut, Checkbox, DragSource, DropTarget, Dropdown, DropdownRuntime,
    InteractionRuntime, KeyButton, Menu, MenuRuntime, Node, NodeRuntime, ScrollPosition, Slider,
    Splitter, SplitterRuntime, TabButton, Tabs, TextInput, TextInputRuntime, UiAction,
    UiInteraction,
};
use crate::navigation::UiNavigation;
use crate::popups::Popups;
use crate::resources::{InputFocus, NodeTree, UiInput, UiInputResult, UiScale, UiScreens, UiTime};
use crate::style::UiStyles;

use self::targets::Targets;

/// The `DragSource` that is held.
#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub(crate) struct UiDrag(Option<HeldSource>);

#[derive(Clone, Copy, Debug)]
pub(crate) struct HeldSource {
    pub source: EntityRef,
    pub start_pixels: Vec2,
    is_dragged: bool,
}

impl UiDrag {
    /// Once the pointer has taken it along.
    pub fn started(&self) -> Option<&HeldSource> {
        self.0.as_ref().filter(|held| held.is_dragged)
    }
}

/// The `KeyButton` that waits for a key.
#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub(crate) struct UiKeyWait {
    pub button: Option<EntityRef>,
}

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub(crate) struct UiScrollBarDrag(Option<HeldScrollBar>);

#[derive(Clone, Copy, Debug)]
pub(crate) struct HeldScrollBar {
    pub node: EntityRef,
    /// From the top of the thumb.
    grab_pixels: f32,
}

impl UiScrollBarDrag {
    pub fn held(&self) -> Option<&HeldScrollBar> {
        self.0.as_ref()
    }
}

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
#[expect(clippy::struct_field_names)]
pub(crate) struct UiPointer {
    last_pixels: Option<Vec2>,
    moved_pixels: Vec2,
    /// Where the held slider's thumb was taken, from its middle; for an endless slider, where it was pressed.
    thumb_offset_pixels: f32,
}

#[derive(plana_world::SystemParam)]
#[system_param(key = UiKey)]
pub(crate) struct Controls<'w> {
    popups: Popups<'w>,
    placed: Query<'w, &'static NodeRuntime>,
    placed_buttons: Query<'w, (EntityId, &'static NodeRuntime), With<Button>>,
    drop_targets: Query<'w, (EntityId, &'static DropTarget, &'static NodeRuntime)>,
    drag_sources: Query<'w, (EntityId, &'static DragSource)>,
    actions: Query<'w, &'static UiAction>,
    shortcuts: Query<'w, (EntityId, &'static ButtonShortcut)>,
    key_buttons: Query<'w, &'static KeyButton>,
    menus: Query<'w, (EntityId, &'static Menu)>,
    tab_buttons: Query<'w, &'static TabButton>,
    splitters: Query<'w, &'static Splitter>,
    text_inputs: Query<'w, (&'static TextInput, &'static TextInputRuntime)>,
    nodes: Query<'w, &'static mut Node>,
    interactions: Query<'w, (EntityId, &'static mut InteractionRuntime)>,
    checkboxes: Query<'w, &'static mut Checkbox>,
    sliders: Query<'w, &'static mut Slider>,
    dropdowns: Query<'w, &'static mut Dropdown>,
    dropdown_states: Query<'w, (EntityId, &'static mut DropdownRuntime)>,
    menu_states: Query<'w, (EntityId, &'static mut MenuRuntime)>,
    tabs: Query<'w, &'static mut Tabs>,
    splitter_states: Query<'w, &'static mut SplitterRuntime>,
    scrolls: Query<'w, (EntityId, &'static mut ScrollPosition)>,
    tree: Res<'w, NodeTree>,
    input: Res<'w, UiInput>,
    screens: Res<'w, UiScreens>,
    styles: Res<'w, UiStyles>,
    scale: Res<'w, UiScale>,
    time: Res<'w, UiTime>,
    focus: ResMut<'w, InputFocus>,
    result: ResMut<'w, UiInputResult>,
    drag: ResMut<'w, UiDrag>,
    scroll_bar_drag: ResMut<'w, UiScrollBarDrag>,
    pointer: ResMut<'w, UiPointer>,
    navigation: ResMut<'w, UiNavigation>,
    key_wait: ResMut<'w, UiKeyWait>,
}

struct Focusing<'w> {
    ui: Controls<'w>,
    targets: Targets,
}

fn find_topmost<'a>(nodes: impl Iterator<Item = (EntityId, &'a NodeRuntime)>) -> Option<EntityId> {
    let topmost = nodes.max_by_key(|(_, placed)| placed.stack_index);
    topmost.map(|(entity, _)| entity)
}

impl Controls<'_> {
    fn node(&self, entity: EntityId) -> Option<&NodeRuntime> {
        self.placed.get(entity)
    }

    /// Where the pointer is on the node as layout put it, before the node's moves.
    fn pointer_on(&self, entity: EntityId, pointer_pixels: Vec2) -> Vec2 {
        self.node(entity).map_or(pointer_pixels, |placed| {
            placed.draw_transform().apply_inverse(pointer_pixels)
        })
    }

    fn is_menu(&self, entity: EntityId) -> bool {
        self.menus.contains(entity)
    }

    fn is_enabled(&self, button: EntityId) -> bool {
        let button = self.popups.buttons.get(button);
        button.is_some_and(|(_, button)| !button.disabled)
    }

    fn is_open(&self, owner: EntityId) -> bool {
        let dropdown = self.dropdown_states.get(owner);
        let menu = self.menu_states.get(owner);
        dropdown.is_some_and(|(_, state)| state.open) || menu.is_some_and(|(_, state)| state.open)
    }

    fn set_open(&mut self, owner: EntityId, open: bool) {
        if let Some((_, state)) = self.dropdown_states.get_mut(owner) {
            state.open = open;
        }
        if let Some((_, state)) = self.menu_states.get_mut(owner) {
            state.open = open;
        }
    }

    fn focused(&self) -> Option<EntityId> {
        self.popups.links.entities.resolve(&self.focus.focused)
    }

    fn set_focus(&mut self, entity: Option<EntityId>) {
        let entities = self.popups.links.entities;
        self.focus.focused = entity.and_then(|entity| entities.find_ref(entity));
    }

    fn is_editing(&self, field: EntityId) -> bool {
        let field = self.text_inputs.get(field);
        field.is_some_and(|(_, state)| state.editing)
    }

    fn ask(&mut self, control: EntityId, value: UiControlValue, text: String) {
        if let Some(action) = self.actions.get(control) {
            self.ask_action(control, action.name, value, text);
        }
    }

    fn ask_action(
        &mut self,
        control: EntityId,
        action: StringId,
        value: UiControlValue,
        text: String,
    ) {
        let links = &self.popups.links;
        let action = links.make_action(control, action, value, text);
        self.result.actions.push(action);
    }

    fn play_click(&mut self, button: EntityId) {
        let button = self.popups.buttons.get(button);
        let style = button.and_then(|(_, button)| self.styles.buttons.get(&button.style));
        let sound = style.and_then(|style| style.click_sound.clone());
        self.result.sounds.extend(sound);
    }

    fn follow_pointer_move(&mut self) {
        let now = self.input.pointer_pixels;
        let last = std::mem::replace(&mut self.pointer.last_pixels, now);
        self.pointer.moved_pixels = match (last, now) {
            (Some(last), Some(now)) => now - last,
            _ => Vec2::ZERO,
        };
        let has_moved = self.pointer.moved_pixels != Vec2::ZERO;
        if has_moved && !self.focused().is_some_and(|field| self.is_editing(field)) {
            self.set_focus(None);
        }
    }

    /// `pointed` is what the pointer, or the focus of a gamepad, is on.
    fn write_interactions(&mut self, held: Option<EntityId>, pointed: Option<EntityId>) {
        let passed_sec = self.time.delta_sec.max(0.001) as f32;
        for (entity, state) in &mut self.interactions {
            let button = self.popups.buttons.get(entity);
            let is_held = held == Some(entity);
            let is_pointed = pointed == Some(entity);
            state.value = if button.is_none_or(|(_, button)| button.disabled) {
                UiInteraction::None
            } else if is_held {
                UiInteraction::Pressed
            } else if is_pointed {
                UiInteraction::Hovered
            } else {
                UiInteraction::None
            };
            state.pointed_sec = if is_pointed && !is_held {
                state.pointed_sec + passed_sec
            } else {
                0.0
            };
        }
    }
}

impl Focusing<'_> {
    fn can_focus(&self, button: EntityId) -> bool {
        self.targets.can_focus(&self.ui, button)
    }

    fn update_targets(&mut self) {
        self.targets = Targets::find(&mut self.ui);
    }

    fn is_reachable(&self, entity: EntityId) -> bool {
        let root = self.ui.popups.links.root_of(entity);
        self.targets.roots.contains(&root)
    }

    /// Returns the button that waits for a key, or took it in this frame: nothing else gets the input then.
    fn wait_for_key(&mut self) -> Option<EntityId> {
        let waiting = self.ui.key_wait.button.take()?;
        let button = self.ui.popups.links.entities.resolve(&waiting)?;
        if !self.can_focus(button) || self.ui.input.focus_lost {
            return None;
        }
        match self.ui.input.pressed_key {
            None => self.ui.key_wait.button = Some(waiting),
            Some(KeyCode::Escape | KeyCode::GamepadStart) => {}
            Some(key) => {
                let action = self.ui.key_buttons.get(button)?.action;
                self.ui.result.chosen_key = Some((action, key));
                self.ui.play_click(button);
            }
        }
        self.ui.result.all_input_used = true;
        self.ui.result.pointer_over_ui = true;
        Some(button)
    }

    fn run(mut self) {
        if let Some(button) = self.wait_for_key() {
            self.ui.navigation.forget_held();
            self.ui.write_interactions(Some(button), None);
            return;
        }
        self.ui.result.all_input_used = self.targets.menu_screen.is_some();
        self.ui.follow_pointer_move();
        if self.ui.input.focus_lost && !self.targets.open_popups.is_empty() {
            self.close_popups_from(0);
            self.update_targets();
        }
        let mut held = self.ui.find_held();
        // While a gamepad is in use, the pointer rests wherever the mouse was left.
        let by_gamepad = self.ui.input.gamepad_in_use;
        let mut pointed = self.find_pointed().filter(|_| !by_gamepad);
        self.scroll_by_wheel(pointed);
        if self.ui.input.pointer_pressed && held.is_none() {
            self.press_scroll_bar(pointed);
        }
        if self.follow_scroll_bar() {
            self.ui.result.pointer_used = true;
            held = None;
            pointed = None;
        } else {
            let open_before = self.targets.open_popups.clone();
            held = self.follow_pointer(held, pointed);
            if self.targets.open_popups != open_before {
                self.update_targets();
            }
        }
        self.navigate();
        let shown_as_pointed = if by_gamepad && self.targets.takes_navigation() {
            self.ui.focused()
        } else {
            pointed
        };
        self.ui.write_interactions(held, shown_as_pointed);
        let dragged = self.ui.drag.started();
        let dragged = dragged.and_then(|drag| {
            let source = self.ui.popups.links.entities.resolve(&drag.source)?;
            Some(self.ui.drag_sources.get(source)?.1.payload.clone())
        });
        self.ui.result.dragged = dragged;
        // What is dragged across an edge from elsewhere does not move the edge.
        let shaping = held.or(pointed.filter(|_| !self.ui.input.pointer_down));
        self.ui.result.pointer_shape = shaping.map_or(PointerShape::Arrow, |entity| {
            self.ui.pointer_shape_on(entity)
        });
        self.ui.result.pointer_over_ui = self.ui.result.pointer_used
            || held.is_some()
            || pointed.is_some()
            || self.targets.takes_navigation();
    }
}

pub(crate) fn follow_input(mut ui: Controls) {
    let targets = Targets::find(&mut ui);
    Focusing { ui, targets }.run();
}
