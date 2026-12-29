//! The Editor's frame: the menu bar, the Main Toolbar, the regions with their tabs and splitters, and the status bar,
//! with the screen of every panel in its place.

use std::rc::Rc;

use log::{error, warn};
use plana_core::error::{Result, ResultContext};
use plana_core::files::Files as _;
use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::reflect::Reflect as _;
use plana_core::string_id::StringId;
use plana_platform::file_system::FileSystem;
use plana_render::SCENE_PICTURE;
use plana_runtime::runtime::{
    Runtime, TOOL_LETTERS, add_text_input, pointer_input, text_input_state,
};
use plana_ui::components::{
    DropdownRuntime, InteractionRuntime, MenuRuntime, Node, NodeArea, NodeRuntime, ScrollPosition,
    Splitter, TabPage, Tabs, TextInput, TextInputRuntime, UiFlexDirection, UiInteraction,
};
use plana_ui::resources::{
    InputFocus, UiDirection, UiInput, UiInputResult, UiLocale, UiRequestedAction, UiScale,
    UiViewport,
};
use plana_ui::values::{UiLength, UiTextArgs};
use plana_ui::{UiFrame, UiImage, UiPurpose, UiWorld, UiWorldConfig};
use plana_world::components::{ChildOf, Name};
use plana_world::entity::EntityId;
use plana_world::pool::Component;
use plana_world::world::{GameResource, World};

use crate::layout::Layout;
use crate::shell_view::{EditorMenuItem, EditorShell};
use crate::shortcuts::TypedField;

const SCREEN: &str = "engine://editor/ui/shell.ui.json";

/// The languages the Editor has string tables for, by their own names.
pub const LANGUAGES: [(&str, &str); 2] = [("en", "English"), ("ko", "한국어")];

/// The tabs of the bottom panel under the 3D Viewport.
const BOTTOM_PANEL_TABS: &str = "tools";

/// A panel's screen file and where it goes in the shell.
#[derive(Clone, Copy)]
pub(crate) struct PanelScreen {
    pub file: &'static str,
    /// The node of the shell that what is outside in the file goes into.
    pub parent: &'static str,
    pub register_view: fn(&mut World),
}

pub struct Shell {
    ui: UiWorld,
    /// The resources that the screens show, of the shell and of every panel.
    views: World,
    display_pixels: Vec2,
    /// How large the desktop shows its programs.
    display_scale: f32,
    /// `None` while it is outside the window or the game holds the mouse.
    pointer_pixels: Option<Vec2>,
    is_typing: bool,
    dragged: Option<String>,
}

fn arrow_key(direction: UiDirection) -> KeyCode {
    match direction {
        UiDirection::Up => KeyCode::Up,
        UiDirection::Down => KeyCode::Down,
        UiDirection::Left => KeyCode::Left,
        UiDirection::Right => KeyCode::Right,
    }
}

fn read_screen(files: &FileSystem, panels: &[PanelScreen]) -> Result<Json> {
    let mut shell = files.read_json(SCREEN).context(SCREEN)?;
    let mut entities = Vec::new();
    for panel in panels {
        let screen = files.read_json(panel.file).context(panel.file)?;
        for entity in screen["entities"].elements() {
            let mut entity = entity.clone();
            let components = &mut entity["components"];
            if !components.contains(ChildOf::NAME) {
                components.set(ChildOf::NAME, json_object! { "parent": panel.parent });
            }
            entities.push(entity);
        }
    }
    if let Json::Array(all) = &mut shell["entities"] {
        all.append(&mut entities);
    }
    Ok(shell)
}

impl Shell {
    /// `action_names` are all that the screens may ask for.
    pub(crate) fn new(
        runtime: &Runtime,
        panels: &[PanelScreen],
        action_names: impl IntoIterator<Item = StringId>,
    ) -> Result<Self> {
        let mut views = World::default();
        views.register_game_resource::<EditorShell>();
        for panel in panels {
            (panel.register_view)(&mut views);
        }
        let (assets, images) = (runtime.assets().clone(), runtime.ui_images());
        let mut ui = UiWorld::new(UiWorldConfig {
            purpose: UiPurpose::Editor,
            resolve_image: Some(Box::new(move |path| images.read(&assets, path))),
            default_language: LANGUAGES[0].0.to_owned(),
            ..UiWorldConfig::new(Rc::new(runtime.files().clone()))
        })?;
        ui.set_glyph_atlas_texture(TOOL_LETTERS);
        ui.set_actions(action_names);
        let wrong_styles = ui.load_styles().context("the Editor's styles")?;
        if let Some(problem) = wrong_styles.into_iter().next() {
            return Err(problem.context("the Editor's styles"));
        }
        ui.set_language(LANGUAGES[0].0)
            .context("the Editor's texts")?;
        let screen = read_screen(runtime.files(), panels)?;
        ui.open_screen(SCREEN, &screen, Some(&views))
            .context(SCREEN)?;
        Ok(Self {
            ui,
            views,
            display_pixels: Vec2::ZERO,
            display_scale: 1.0,
            pointer_pixels: None,
            is_typing: false,
            dragged: None,
        })
    }

    /// For the renderer: the draw list and the pictures of the letters.
    pub fn ui(&self) -> &UiWorld {
        &self.ui
    }
    pub fn ui_mut(&mut self) -> &mut UiWorld {
        &mut self.ui
    }

    /// What the shell, or the panel with this view, shows.
    pub fn view<T: GameResource>(&mut self) -> &mut T {
        self.views
            .resource_mut()
            .expect("the shell registers the view of every panel")
    }
    pub fn views(&self) -> &World {
        &self.views
    }

    /// In every frame, also in one whose input goes elsewhere.
    pub(crate) fn follow_pointer(&mut self, runtime: &mut Runtime, input: &InputFrame) {
        self.display_pixels = runtime.window_size();
        self.display_scale = runtime.platform().display_scale();
        let is_locked = runtime.platform().is_mouse_locked();
        self.pointer_pixels = input.pointer_position.filter(|_| !is_locked);
    }

    /// Nothing is under the pointer any more, so no tooltip stays open.
    pub(crate) fn leave_pointer(&mut self) {
        self.ui.handle_input(UiInput::default());
    }

    /// Returns what the person asked for.
    pub(crate) fn handle_input(
        &mut self,
        runtime: &mut Runtime,
        input: &InputFrame,
    ) -> Vec<UiRequestedAction> {
        let mut offered = UiInput {
            pressed_direction: UiDirection::find(|it| input.was_key_pressed(arrow_key(it))),
            held_direction: UiDirection::find(|it| input.is_key_down(arrow_key(it))),
            confirm_pressed: input.was_key_pressed(KeyCode::Enter),
            cancel_pressed: input.was_key_pressed(KeyCode::Escape),
            ..pointer_input(input, self.pointer_pixels)
        };
        if self.is_typing {
            let typed = runtime.platform().take_text_input();
            add_text_input(runtime.platform(), typed, &mut offered);
        }
        let used = self.ui.handle_input(offered);
        self.dragged.clone_from(&used.dragged);
        runtime.platform().ask_pointer_shape(used.pointer_shape);
        if let Some(copied) = &used.copied_text {
            runtime.platform().set_clipboard_text(copied);
        }
        self.follow_typing(runtime, used)
    }

    fn follow_typing(
        &mut self,
        runtime: &mut Runtime,
        used: UiInputResult,
    ) -> Vec<UiRequestedAction> {
        let is_typing = used.text_area.is_some();
        if is_typing || self.is_typing {
            runtime.platform().set_text_input(&text_input_state(&used));
        }
        self.is_typing = is_typing;
        used.actions
    }

    /// Leaves the field being typed in, as a click elsewhere does. Returns what the field asks for.
    pub fn finish_typing(&mut self, runtime: &mut Runtime) -> Vec<UiRequestedAction> {
        if !self.is_typing {
            return Vec::new();
        }
        self.ui.world_mut().set_resource(InputFocus::default());
        let used = self.ui.handle_input(UiInput {
            pointer_pixels: self.pointer_pixels,
            ..UiInput::default()
        });
        self.follow_typing(runtime, used)
    }

    /// Lays out and draws the shell over the whole window.
    pub(crate) fn update(&mut self, runtime: &Runtime, delta_sec: f64) {
        self.ui.set_texture(
            StringId::new("viewport"),
            UiImage {
                texture: SCENE_PICTURE,
                size_pixels: runtime.game_view_size(),
            },
        );
        // As large as the other programs of the desktop at every size of the window.
        if let Some(scale) = self.ui.world_mut().resource_mut::<UiScale>() {
            scale.reference_width_pixels = self.display_pixels.x.max(1.0);
            scale.reference_height_pixels = self.display_pixels.y.max(1.0);
            scale.user_scale = self.display_scale;
        }
        let frame = UiFrame {
            delta_sec,
            display: UiViewport {
                width_pixels: self.display_pixels.x as u32,
                height_pixels: self.display_pixels.y as u32,
            },
            image_revision: runtime.ui_image_revision(),
            ..UiFrame::default()
        };
        if let Err(problem) = self.ui.update(Some(&self.views), &frame) {
            error!("Editor UI: {}", problem.message);
        }
    }

    /// The path or the uuid that is dragged.
    pub fn dragged(&self) -> Option<&str> {
        self.dragged.as_deref()
    }
    /// Display pixels of one px of the screens.
    pub fn scale(&self) -> f32 {
        let scale = self.ui.world().resource::<UiScale>();
        scale.map_or(1.0, |scale| scale.factor)
    }
    pub fn display_pixels(&self) -> Vec2 {
        self.display_pixels
    }
    pub fn pointer(&self) -> Option<Vec2> {
        self.pointer_pixels
    }

    fn component<T: Component>(&self, node: &str) -> Option<&T> {
        let world = self.ui.world();
        world.get(world.find_by_name(node)?)
    }

    /// Where the node shows, in display pixels.
    pub fn find_node(&self, name: &str) -> Option<NodeArea> {
        self.ui.find_node_area(name)
    }
    /// Also while it does not show.
    pub fn has_node(&self, name: &str) -> bool {
        self.ui.world().find_by_name(name).is_some()
    }
    pub fn is_pointer_on(&self, node: &str) -> bool {
        self.pointer_pixels
            .zip(self.find_node(node))
            .is_some_and(|(pointer, area)| area.contains(pointer))
    }
    /// Whether the left button went down on this node and is still down.
    pub fn is_held(&self, node: &str) -> bool {
        self.component::<InteractionRuntime>(node)
            .is_some_and(|pointer| pointer.value == UiInteraction::Pressed)
    }
    /// While a menu or a drop-down list is open, the arrow keys, Enter and Escape are for it.
    pub fn is_menu_open(&self) -> bool {
        let world = self.ui.world();
        let is_menu_open = world.query::<&MenuRuntime>().iter().any(|menu| menu.open);
        is_menu_open
            || world
                .query::<&DropdownRuntime>()
                .iter()
                .any(|list| list.open)
    }

    /// The text field that keys type in.
    pub fn typed_field(&self) -> Option<TypedField> {
        if !self.is_typing {
            return None;
        }
        let world = self.ui.world();
        let focus = world.resource::<InputFocus>()?;
        let field = world.entities().resolve(&focus.focused);
        let text = field.and_then(|field| world.get::<TextInput>(field));
        let state = field.and_then(|field| world.get::<TextInputRuntime>(field));
        Some(TypedField {
            holds_text: text.is_some_and(|field| !field.text.is_empty()),
            has_undone_typing: state.is_some_and(|state| !state.redo_states.is_empty()),
        })
    }
    /// Starts typing in this field with the caret at the end, first giving it `text` where there is one.
    pub fn edit_text(&mut self, field: &str, text: Option<String>) {
        if !self.ui.edit_text(field, text) {
            warn!("The Editor has no text field named '{field}'");
        }
    }
    /// Replaces what the field being typed in holds, as if the person had typed it.
    pub fn retype(&mut self, text: &str) {
        self.ui.retype(text);
    }
    pub fn field_text(&self, field: &str) -> &str {
        self.component::<TextInput>(field)
            .map_or("", |field| &field.text)
    }
    /// The focus and the caret stay where they are.
    pub fn add_field_line(&mut self, field: &str, line: &str) {
        let world = self.ui.world_mut();
        let field = world.find_by_name(field);
        if let Some(field) = field.and_then(|field| world.get_mut::<TextInput>(field)) {
            if !field.text.is_empty() {
                field.text.push('\n');
            }
            field.text.push_str(line);
        }
    }

    fn scroll_mut(&mut self, node: &str) -> Option<&mut f32> {
        let world = self.ui.world_mut();
        let entity = world.find_by_name(node)?;
        let scroll = world.get_mut::<ScrollPosition>(entity)?;
        Some(&mut scroll.offset_pixels.y)
    }
    fn scroll_end(&self, node: &str) -> Option<f32> {
        let placed = self.component::<NodeRuntime>(node)?;
        Some(placed.scroll_reach_pixels().y)
    }
    /// How far the node is scrolled down.
    pub fn scroll_pixels(&self, node: &str) -> f32 {
        self.component::<ScrollPosition>(node)
            .map_or(0.0, |scroll| scroll.offset_pixels.y)
    }
    /// A little short of the end counts too, so that a new line is followed.
    pub fn is_scrolled_to_end(&self, node: &str) -> bool {
        const NEAR_PIXELS: f32 = 40.0;
        self.scroll_end(node)
            .is_some_and(|end| self.scroll_pixels(node) >= end - NEAR_PIXELS)
    }
    pub fn scroll_to_end(&mut self, node: &str) {
        let end = self.scroll_end(node);
        if let Some((offset, end)) = self.scroll_mut(node).zip(end) {
            *offset = end;
        }
    }
    /// Scrolls as little as shows this part of the node's content.
    pub fn scroll_into_view(&mut self, node: &str, top_pixels: f32, bottom_pixels: f32) {
        let area = self.find_node(node);
        if let Some((offset, area)) = self.scroll_mut(node).zip(area) {
            *offset = offset
                .max(bottom_pixels - area.size_pixels.y)
                .min(top_pixels);
        }
    }
    pub fn scroll_to_start(&mut self, node: &str) {
        self.scroll_into_view(node, 0.0, 0.0);
    }

    /// The order of children stays that of the screen file.
    pub fn move_node(&mut self, node: &str, parent: &str) {
        let world = self.ui.world_mut();
        let (Some(node), Some(parent)) = (world.find_by_name(node), world.find_by_name(parent))
        else {
            return;
        };
        if world.parent_of(node) != Some(parent) {
            let parent = world.entities().find_ref(parent);
            world.insert(node, ChildOf { parent });
        }
    }

    pub fn set_language(&mut self, language: &str) -> Result<()> {
        self.ui.set_language(language)
    }
    pub fn language(&self) -> &str {
        let locale = self.ui.world().resource::<UiLocale>();
        locale.map_or(LANGUAGES[0].0, |locale| &locale.language)
    }
    pub fn text(&self, key: &str) -> String {
        self.text_with(key, [])
    }
    /// With the values of its {name} places.
    pub fn text_with<const N: usize>(&self, key: &str, values: [(&str, Json); N]) -> String {
        let mut args = UiTextArgs::default();
        for (name, value) in values {
            args.set(name, value);
        }
        self.ui.text(StringId::new(key), &args)
    }
    pub fn menu_item_text(&self, item: &EditorMenuItem) -> String {
        self.text_with(item.label.text(), [("text", item.text.as_str().into())])
    }

    pub fn is_page_selected(&self, tabs: &str, page: &str) -> bool {
        self.component::<Tabs>(tabs)
            .is_some_and(|tabs| tabs.selected == StringId::new(page))
    }
    /// Brings the tab of this page to the front.
    pub fn select_page(&mut self, page: &str) {
        let world = self.ui.world_mut();
        let Some(page) = world.find_by_name(page) else {
            return;
        };
        let name = world.get::<TabPage>(page).map(|page| page.name);
        let Some((region, name)) = world.parent_of(page).zip(name) else {
            return;
        };
        if let Some(tabs) = world.get_mut::<Tabs>(region) {
            tabs.selected = name;
        }
        if world.name_of(region) == BOTTOM_PANEL_TABS {
            self.view::<EditorShell>().bottom_panel_shown = true;
        }
    }

    pub(crate) fn remember_layout(&mut self, layout: &mut Layout) {
        let world = self.ui.world_mut();
        layout.panel_sizes.clear();
        for (panel, is_wide) in list_split_panels(world) {
            let name = world.name_of(panel).to_owned();
            if let Some(UiLength::Px(pixels)) = split_length(world, panel, is_wide) {
                layout.panel_sizes.insert(name, *pixels);
            }
        }
        let tabs = world.query::<(&Tabs, &Name)>();
        layout.selected_tabs = tabs
            .iter()
            .map(|(tabs, name)| (name.name.clone(), tabs.selected.text().to_owned()))
            .collect();
        layout.bottom_panel_shown = self.view::<EditorShell>().bottom_panel_shown;
    }

    pub(crate) fn restore_layout(&mut self, layout: &Layout) {
        let world = self.ui.world_mut();
        for (panel, is_wide) in list_split_panels(world) {
            let kept = layout.panel_sizes.get(world.name_of(panel)).copied();
            if let Some((length, kept)) = split_length(world, panel, is_wide).zip(kept) {
                *length = UiLength::Px(kept);
            }
        }
        // By the pages there are, so a tab that is gone leaves the first one selected.
        let pages: Vec<_> = {
            let pages = world.query::<(EntityId, &TabPage)>();
            pages.iter().map(|(page, tab)| (page, tab.name)).collect()
        };
        for (page, name) in pages {
            let Some(region) = world.parent_of(page) else {
                continue;
            };
            let kept = layout.selected_tabs.get(world.name_of(region));
            if kept.is_some_and(|kept| kept == name.text())
                && let Some(tabs) = world.get_mut::<Tabs>(region)
            {
                tabs.selected = name;
            }
        }
        self.view::<EditorShell>().bottom_panel_shown = layout.bottom_panel_shown;
    }
}

/// The panels that a splitter resizes, and whether in width.
fn list_split_panels(world: &World) -> Vec<(EntityId, bool)> {
    let splitters = world.query::<(EntityId, &Splitter)>();
    let panels = splitters.iter().filter_map(|(entity, splitter)| {
        let panel = world.entities().resolve(&splitter.target)?;
        let around = world.get::<Node>(world.parent_of(entity)?)?;
        Some((panel, around.flex_direction == UiFlexDirection::Row))
    });
    panels.collect()
}

fn split_length(world: &mut World, panel: EntityId, is_wide: bool) -> Option<&mut UiLength> {
    let node = world.get_mut::<Node>(panel)?;
    Some(if is_wide {
        &mut node.width
    } else {
        &mut node.height
    })
}
