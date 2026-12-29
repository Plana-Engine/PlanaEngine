//! What the pointer, the keys and the gamepad do to buttons and controls.

use plana_core::input::{KeyCode, PointerShape};
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_world::Resource;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::{Query, With};
use plana_world::world::params::{Res, ResMut};
use rustc_hash::FxHashSet;

use crate::UiKey;
use crate::components::{
    Button, ButtonShortcut, Checkbox, DragSource, DropTarget, Dropdown, DropdownRuntime,
    InteractionRuntime, KeyButton, Menu, MenuRuntime, Node, NodeArea, NodeRuntime, ScrollPosition,
    Slider, Splitter, SplitterRuntime, TabButton, Tabs, TextInput, TextInputRuntime, UiAction,
    UiFlexDirection, UiInteraction, UiOverflow,
};
use crate::controls::{ScrollBar, SliderTrack};
use crate::navigation::{
    MoveCause, UiNavigation, find_farthest_behind, find_nearest, find_nearest_ahead,
};
use crate::popups::Popups;
use crate::resources::{
    InputFocus, NodeTree, UiDirection, UiInput, UiInputMode, UiInputResult, UiRequestedAction,
    UiScale, UiScreens, UiTime,
};
use crate::scrolling::{scroll_by, scroll_into_view};
use crate::style::UiStyles;
use crate::values::UiLength;

const DRAG_START_PIXELS: f32 = 4.0;
const WHEEL_STEP_REFERENCE_PIXELS: f32 = 96.0;
const FULL_SCROLL_REFERENCE_PIXELS_PER_SEC: f32 = 1500.0;
/// How far the pointer goes for the whole of an endless slider, however wide that is drawn.
const ENDLESS_TRAVEL_REFERENCE_PIXELS: f32 = 200.0;
/// What a splitter leaves of the node on its other side.
const SMALLEST_NEIGHBOR_REFERENCE_PIXELS: f32 = 160.0;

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

#[derive(Clone, Copy)]
struct MenuScreen {
    /// Its place in `UiScreens`.
    layer: usize,
    cancel_action: Option<StringId>,
}

/// What input can reach.
#[derive(Default)]
struct Targets {
    /// The highest screen that takes all input.
    menu_screen: Option<MenuScreen>,
    roots: FxHashSet<EntityId>,
    buttons: FxHashSet<EntityId>,
    /// The dropdowns and menus that are open, each in the list of the one before.
    open_popups: Vec<EntityId>,
}

struct Focusing<'w> {
    ui: Controls<'w>,
    targets: Targets,
}

fn find_topmost<'a>(nodes: impl Iterator<Item = (EntityId, &'a NodeRuntime)>) -> Option<EntityId> {
    let topmost = nodes.max_by_key(|(_, placed)| placed.stack_index);
    topmost.map(|(entity, _)| entity)
}

/// The way in which a splitter's nodes stand side by side.
#[derive(Clone, Copy)]
enum Axis {
    Across,
    Down,
}
impl Axis {
    fn of(self, value: Vec2) -> f32 {
        match self {
            Self::Across => value.x,
            Self::Down => value.y,
        }
    }
}

impl Targets {
    fn takes_navigation(&self) -> bool {
        self.menu_screen.is_some() || !self.open_popups.is_empty()
    }
    fn popup_place(&self, owner: Option<EntityId>) -> Option<usize> {
        let owner = owner?;
        self.open_popups.iter().position(|open| *open == owner)
    }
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
    fn scrolls_down(&self, entity: EntityId) -> bool {
        let node = self.nodes.get(entity);
        node.is_some_and(|node| node.overflow_y == UiOverflow::Scroll)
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

    fn slider_track(&self, entity: EntityId) -> Option<SliderTrack> {
        let style = self.styles.sliders.get(&self.sliders.get(entity)?.style)?;
        Some(SliderTrack::new(
            self.node(entity)?,
            style,
            self.scale.factor,
        ))
    }

    fn scroll_bar(&self, entity: EntityId) -> Option<ScrollBar> {
        let bar = self.scrolls.get(entity)?.1.bar?;
        let style = self.styles.scroll_bars.get(&bar)?;
        let scale = self.scale.pixels_per_reference_pixel();
        ScrollBar::new(self.node(entity)?, style, scale)
    }

    fn set_slider_value(&mut self, entity: EntityId, asked: f32) -> bool {
        let Some(slider) = self.sliders.get_mut(entity) else {
            return false;
        };
        let next = slider.clamp(asked);
        if next == slider.value {
            return false;
        }
        slider.value = next;
        self.ask(entity, UiControlValue::Slider(next), String::new());
        true
    }

    fn step_slider(&mut self, entity: EntityId, direction: UiDirection) -> bool {
        let Some(slider) = self.sliders.get(entity) else {
            return false;
        };
        let direction = match direction {
            UiDirection::Right => 1.0,
            UiDirection::Left => -1.0,
            UiDirection::Up | UiDirection::Down => return false,
        };
        let step = if slider.step > 0.0 {
            slider.step
        } else {
            (slider.max - slider.min) / 10.0
        };
        if self.set_slider_value(entity, slider.value + direction * step) {
            self.play_click(entity);
        }
        true
    }

    fn drag_slider(&mut self, entity: EntityId, pointer_pixels: Vec2) {
        let Some(slider) = self.sliders.get(entity) else {
            return;
        };
        let pointer_x = self.pointer_on(entity, pointer_pixels).x;
        let thumb_x = pointer_x - self.pointer.thumb_offset_pixels;
        let range = slider.max - slider.min;
        let asked = if slider.endless {
            let travel_pixels =
                ENDLESS_TRAVEL_REFERENCE_PIXELS * self.scale.pixels_per_reference_pixel();
            f32::midpoint(slider.min, slider.max) + thumb_x * range / travel_pixels
        } else if let Some(track) = self.slider_track(entity) {
            slider.min + track.fraction_at(thumb_x) * range
        } else {
            return;
        };
        self.set_slider_value(entity, asked);
    }

    /// Taken by its thumb, a slider moves only with the pointer; elsewhere the thumb jumps to it.
    fn take_slider(&mut self, entity: EntityId, pointer_pixels: Vec2) {
        let Some(slider) = self.sliders.get(entity) else {
            return;
        };
        let pointer_x = self.pointer_on(entity, pointer_pixels).x;
        let thumb = self.slider_track(entity).map(|track| {
            let offset = pointer_x - track.thumb_x(slider.fraction());
            (offset, 0.5 * track.thumb_size.x)
        });
        self.pointer.thumb_offset_pixels = if slider.endless {
            pointer_x
        } else {
            thumb.map_or(
                0.0,
                |(offset, reach)| {
                    if offset.abs() <= reach { offset } else { 0.0 }
                },
            )
        };
        self.play_click(entity);
    }

    fn splitter_axis(&self, splitter: EntityId) -> Axis {
        let parent = self.popups.links.parent_of(splitter);
        let direction = parent
            .and_then(|parent| self.nodes.get(parent))
            .map_or(UiFlexDirection::Row, |node| node.flex_direction);
        match direction {
            UiFlexDirection::Row | UiFlexDirection::RowReverse => Axis::Across,
            UiFlexDirection::Column | UiFlexDirection::ColumnReverse => Axis::Down,
        }
    }

    fn pointer_shape_on(&self, entity: EntityId) -> PointerShape {
        if !self.splitters.contains(entity) {
            return PointerShape::Arrow;
        }
        match self.splitter_axis(entity) {
            Axis::Across => PointerShape::ResizeAcross,
            Axis::Down => PointerShape::ResizeDown,
        }
    }

    /// How much the node on the other side of the splitter can still give away.
    fn find_room_beside(&self, splitter: EntityId, own: f32, side: f32, axis: Axis) -> f32 {
        let siblings = match self.popups.links.parent_of(splitter) {
            Some(parent) => self.tree.children(parent),
            None => &self.tree.roots,
        };
        let away = |placed: &NodeRuntime| (axis.of(placed.position_pixels) - own) * side;
        let neighbor = siblings
            .iter()
            .filter(|sibling| **sibling != splitter)
            .filter_map(|sibling| self.node(*sibling))
            .filter(|placed| placed.shown && away(placed) > 0.0)
            .min_by(|a, b| away(a).total_cmp(&away(b)));
        neighbor.map_or(f32::MAX, |placed| {
            let size = axis.of(placed.size_pixels) / self.scale.pixels_per_reference_pixel();
            (size - SMALLEST_NEIGHBOR_REFERENCE_PIXELS).max(0.0)
        })
    }

    fn take_splitter(&mut self, entity: EntityId, pointer_pixels: Vec2) -> Option<()> {
        let splitter = self.splitters.get(entity)?;
        let target = self.popups.links.entities.resolve(&splitter.target)?;
        let axis = self.splitter_axis(entity);
        let placed = self.node(target)?;
        let own = axis.of(self.node(entity)?.position_pixels);
        // 1 when the target is before the splitter, so that it grows as the pointer goes on.
        let direction = if axis.of(placed.position_pixels) < own {
            1.0
        } else {
            -1.0
        };
        let size = axis.of(placed.size_pixels) / self.scale.pixels_per_reference_pixel();
        let room = self.find_room_beside(entity, own, direction, axis);
        *self.splitter_states.get_mut(entity)? = SplitterRuntime {
            dragging: true,
            start_pointer_pixels: axis.of(self.pointer_on(entity, pointer_pixels)),
            start_size_reference_pixels: size,
            largest_reference_pixels: size + room,
            direction,
        };
        Some(())
    }

    fn drag_splitter(&mut self, entity: EntityId, pointer_pixels: Vec2) -> Option<()> {
        let splitter = self.splitters.get(entity)?;
        let drag = self.splitter_states.get(entity).filter(|it| it.dragging)?;
        let target = self.popups.links.entities.resolve(&splitter.target)?;
        let axis = self.splitter_axis(entity);
        let pointer = axis.of(self.pointer_on(entity, pointer_pixels));
        let moved_pixels = pointer - drag.start_pointer_pixels;
        let moved = drag.direction * moved_pixels / self.scale.pixels_per_reference_pixel();
        let size = (drag.start_size_reference_pixels + moved)
            .min(drag.largest_reference_pixels)
            .max(splitter.min_pixels);
        let target = self.nodes.get_mut(target)?;
        match axis {
            Axis::Across => target.width = UiLength::Px(size),
            Axis::Down => target.height = UiLength::Px(size),
        }
        Some(())
    }

    fn start_hold(&mut self, held: EntityId, pointer_pixels: Vec2) {
        self.take_slider(held, pointer_pixels);
        self.take_splitter(held, pointer_pixels);
        if self.drag_sources.contains(held) {
            self.drag.0 = Some(HeldSource {
                source: self.popups.links.entities.make_ref(held),
                start_pixels: pointer_pixels,
                is_dragged: false,
            });
        }
    }

    fn follow_hold(&mut self, held: EntityId, pointer_pixels: Vec2) {
        self.drag_slider(held, pointer_pixels);
        self.drag_splitter(held, pointer_pixels);
        if let Some(drag) = &mut self.drag.0
            && self.popups.links.entities.resolve(&drag.source) == Some(held)
            && (pointer_pixels - drag.start_pixels).length() >= DRAG_START_PIXELS
        {
            drag.is_dragged = true;
        }
    }

    /// Lets go of what is held, without a click or a drop. Returns whether it was being dragged.
    fn stop_hold(&mut self, held: EntityId) -> bool {
        if let Some(drag) = self.splitter_states.get_mut(held) {
            drag.dragging = false;
        }
        self.drag.0.take().is_some_and(|drag| {
            drag.is_dragged && self.popups.links.entities.resolve(&drag.source) == Some(held)
        })
    }

    fn find_held(&mut self) -> Option<EntityId> {
        let mut interactions = self.interactions.iter();
        let (held, _) = interactions.find(|(_, state)| state.value == UiInteraction::Pressed)?;
        if self.is_enabled(held) {
            return Some(held);
        }
        self.stop_hold(held);
        None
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

    /// The nearest node around `entity` that scrolls down.
    fn scroller_around(&self, entity: EntityId) -> Option<EntityId> {
        let mut around = self.popups.links.ancestry(entity).skip(1);
        around.find(|at| self.scrolls.contains(*at) && self.scrolls_down(*at))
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

impl Targets {
    fn find(ui: &mut Controls) -> Self {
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

    fn can_focus(&self, ui: &Controls, button: EntityId) -> bool {
        self.buttons.contains(&button)
            && ui.is_enabled(button)
            && ui.node(button).is_some_and(NodeRuntime::is_visible)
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

    fn close_popups_from(&mut self, first: usize) {
        for owner in self.targets.open_popups.drain(first..) {
            self.ui.set_open(owner, false);
        }
    }
    fn close_popup(&mut self, owner: EntityId) {
        if let Some(place) = self.targets.popup_place(Some(owner)) {
            self.close_popups_from(place);
        }
    }
    fn open_popup(&mut self, owner: EntityId) {
        let holder = self.ui.popups.owner_of(owner);
        let kept = self.targets.popup_place(holder).map_or(0, |at| at + 1);
        self.close_popups_from(kept);
        self.ui.set_open(owner, true);
        self.targets.open_popups.push(owner);
    }
    /// The innermost open list, when a dropdown opened it.
    fn open_dropdown(&self) -> Option<EntityId> {
        let inner = self.targets.open_popups.last().copied();
        inner.filter(|owner| self.ui.dropdowns.contains(*owner))
    }
    fn is_menu_open(&self) -> bool {
        let outer = self.targets.open_popups.first();
        outer.is_some_and(|outer| self.ui.is_menu(*outer))
    }

    fn find_pointed(&self) -> Option<EntityId> {
        let pointer_pixels = self.ui.input.pointer_pixels?;
        find_topmost(self.ui.placed_buttons.iter().filter(|(entity, placed)| {
            placed.is_under(pointer_pixels) && self.targets.buttons.contains(entity)
        }))
    }

    /// The highest node that scrolls down and matches, unless the pointed button covers it.
    fn find_scroller(
        &self,
        pointed: Option<EntityId>,
        matches: impl Fn(EntityId, &NodeRuntime) -> bool,
    ) -> Option<EntityId> {
        let ui = &self.ui;
        let scrollers = ui.scrolls.iter();
        let scrollers = scrollers.filter_map(|(entity, _)| Some((entity, ui.node(entity)?)));
        let scroller = find_topmost(scrollers.filter(|(entity, placed)| {
            placed.is_visible()
                && ui.scrolls_down(*entity)
                && self.is_reachable(*entity)
                && matches(*entity, placed)
        }))?;
        let is_covered = pointed.is_some_and(|pointed| {
            let height = |entity| ui.node(entity).map(|placed| placed.stack_index);
            height(pointed) >= height(scroller) && !ui.popups.links.is_within(pointed, scroller)
        });
        (!is_covered).then_some(scroller)
    }

    fn scroll_by_wheel(&mut self, pointed: Option<EntityId>) {
        let steps = self.ui.input.wheel_steps;
        let Some(pointer_pixels) = self.ui.input.pointer_pixels.filter(|_| steps != 0.0) else {
            return;
        };
        let scroller = self.find_scroller(pointed, |_, placed| placed.is_under(pointer_pixels));
        let ui = &mut self.ui;
        if let Some(scroller) = scroller
            && let Some(placed) = ui.placed.get(scroller)
            && let Some((_, scroll)) = ui.scrolls.get_mut(scroller)
        {
            scroll_by(
                scroll,
                placed,
                -steps * WHEEL_STEP_REFERENCE_PIXELS,
                &ui.scale,
            );
            ui.result.wheel_used = true;
        }
    }

    fn press_scroll_bar(&mut self, pointed: Option<EntityId>) -> Option<()> {
        let pointer_pixels = self.ui.input.pointer_pixels?;
        let node = self.find_scroller(pointed, |entity, _| {
            let bar = self.ui.scroll_bar(entity);
            bar.is_some_and(|bar| bar.is_on_track(self.ui.pointer_on(entity, pointer_pixels)))
        })?;
        let bar = self.ui.scroll_bar(node)?;
        let on_thumb = self.ui.pointer_on(node, pointer_pixels).y - bar.thumb_min.y;
        let hits_thumb = (0.0..=bar.thumb_size.y).contains(&on_thumb);
        self.ui.scroll_bar_drag.0 = Some(HeldScrollBar {
            node: self.ui.popups.links.entities.make_ref(node),
            grab_pixels: if hits_thumb {
                on_thumb
            } else {
                bar.thumb_size.y * 0.5
            },
        });
        self.ui.set_focus(None);
        Some(())
    }

    /// Returns whether a scroll bar is or was held in this frame.
    fn follow_scroll_bar(&mut self) -> bool {
        let ui = &mut self.ui;
        let Some(drag) = ui.scroll_bar_drag.0 else {
            return false;
        };
        let Some(node) = ui.popups.links.entities.resolve(&drag.node) else {
            return false;
        };
        if !ui.input.pointer_down {
            ui.scroll_bar_drag.0 = None;
            return true;
        }
        if let Some(bar) = ui.scroll_bar(node)
            && let Some(pointer_pixels) = ui.input.pointer_pixels
            && let pointer = ui.pointer_on(node, pointer_pixels)
            && let Some((_, scroll)) = ui.scrolls.get_mut(node)
        {
            let thumb_top = pointer.y - drag.grab_pixels - bar.track_min.y;
            let fraction = if bar.travel_pixels > 0.0 {
                (thumb_top / bar.travel_pixels).clamp(0.0, 1.0)
            } else {
                0.0
            };
            scroll.offset_pixels.y =
                fraction * bar.reach_pixels / ui.scale.pixels_per_reference_pixel();
        }
        true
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

    fn follow_pointer_through_menus(&mut self, pointed: EntityId) {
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

    fn select_tab(&mut self, button: EntityId, page: StringId) {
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
    fn choose_option(&mut self, button: EntityId, keeps_focus: bool) -> bool {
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
        if keeps_focus {
            self.ui.set_focus(Some(owner));
        }
        true
    }

    /// Does what a click on the button does.
    fn activate(&mut self, button: EntityId, keeps_focus: bool) {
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
        if self.choose_option(button, keeps_focus) {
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
            if keeps_focus {
                self.ui.set_focus(Some(outer));
            }
        }
        self.ui.play_click(button);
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
            self.activate(pointed, false);
        }
        Some(pointed)
    }

    /// The right button takes the row as a click does and opens the menu that is meant for it.
    fn open_row_menu(&mut self, pointed: Option<EntityId>) -> Option<()> {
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
        self.activate(control, false);
        let pointer = self.ui.pointer_on(region, pointer_pixels);
        let scale = self.ui.scale.pixels_per_reference_pixel();
        let place = (pointer - self.ui.node(region)?.position_pixels) / scale;
        let node = self.ui.nodes.get_mut(menu)?;
        node.left = UiLength::Px(place.x);
        node.top = UiLength::Px(place.y);
        self.open_popup(menu);
        Some(())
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
                self.activate(pointed, false);
            }
        } else if pointed == Some(held) && !was_dragged {
            self.activate(held, false);
        }
    }

    /// Returns the button that is still held after this frame's pointer input.
    fn follow_pointer(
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
        let nodes = &ui.nodes;
        let scrolls_down = |at| {
            let node = nodes.get(at);
            node.is_some_and(|node| node.overflow_y == UiOverflow::Scroll)
        };
        scroll_into_view(
            next,
            &ui.popups.links,
            &ui.placed,
            scrolls_down,
            &mut ui.scrolls,
            &ui.scale,
        );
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

    /// Scrolls what the focus is in, or else the highest text or list on the screen.
    fn scroll_without_pointer(&mut self, focused: Option<EntityId>) {
        let speed = self.ui.input.scroll_speed;
        if speed == 0.0 {
            return;
        }
        let can_scroll = |placed: &NodeRuntime| placed.scroll_reach_pixels().y > 0.0;
        let around = focused.and_then(|focused| self.ui.scroller_around(focused));
        let around = around.filter(|around| self.ui.node(*around).is_some_and(can_scroll));
        let scroller = around.or_else(|| self.find_scroller(None, |_, placed| can_scroll(placed)));
        let ui = &mut self.ui;
        if let Some(scroller) = scroller
            && let Some(placed) = ui.placed.get(scroller)
            && let Some((_, scroll)) = ui.scrolls.get_mut(scroller)
        {
            let pixels = speed * FULL_SCROLL_REFERENCE_PIXELS_PER_SEC * ui.time.delta_sec as f32;
            scroll_by(scroll, placed, pixels, &ui.scale);
            ui.result.navigation_used = true;
        }
    }

    fn press_shortcut(&mut self) {
        let pressed = &self.ui.input.pressed_actions;
        let shortcuts = self.ui.shortcuts.iter();
        let mut asked = shortcuts.filter(|(_, shortcut)| pressed.contains(&shortcut.action));
        let asked = asked.find(|(button, _)| self.can_focus(*button));
        if let Some((button, shortcut)) = asked {
            self.ui.result.shortcut_used = Some(shortcut.action);
            self.activate(button, true);
        }
    }

    fn navigate(&mut self) {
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
            self.activate(focused, true);
            self.ui.result.navigation_used = true;
        }
        if self.ui.input.cancel_pressed && self.cancel() {
            self.ui.result.navigation_used = true;
        }
        focused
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
