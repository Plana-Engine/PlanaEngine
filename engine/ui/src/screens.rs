//! The open screens: their files, the entities that they make together, and which of them has the focus.

use std::collections::BTreeSet;
use std::rc::Rc;

use plana_core::bail;
use plana_core::error::{Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect as _;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::components::ChildOf;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::scene::{SCHEMA_VERSION, hot_reload_scene, load_scene};
use plana_world::world::World;

use crate::list::{ListTemplates, despawn_rows_of};
use crate::resources::{FileOrder, InputFocus, UiInputMode, UiScreenLayer, UiScreens};
use crate::screen_file::{ScreenFile, check_screen_styles};
use crate::style::UiStyles;

#[derive(Default)]
pub(crate) struct Screens {
    pub open: Vec<Rc<ScreenFile>>,
    /// The scene of all open screens, once one was opened.
    scene: Option<Json>,
    pub preview_item: Option<Rc<Json>>,
    pub templates: ListTemplates,
    pub components: BTreeSet<&'static str>,
    pub action_names: BTreeSet<StringId>,
}

/// One scene that holds the entities of every open screen.
fn merge_scenes(open: &[Rc<ScreenFile>]) -> Json {
    let mut scene = open.last().map_or_else(
        || json_object! { "schema_version": SCHEMA_VERSION, "scene_name": "" },
        |screen| screen.scene.clone(),
    );
    let entities = open
        .iter()
        .flat_map(|screen| screen.scene["entities"].elements())
        .cloned();
    scene.set("entities", Json::Array(entities.collect()));
    scene
}

fn find_entity(ui: &World, entry: &Json) -> Option<EntityId> {
    ui.entities()
        .find_by_uuid(Uuid::parse(entry.str_or("uuid", ""))?)
}

fn make_layer(ui: &World, screen: &ScreenFile) -> UiScreenLayer {
    let entities = screen.scene["entities"].elements().iter();
    let roots = entities.filter(|entry| !entry["components"].contains(ChildOf::NAME));
    UiScreenLayer {
        path: screen.path.clone(),
        input_mode: screen.input_mode,
        cancel_action: screen.cancel_action,
        roots: roots
            .filter_map(|root| ui.entities().find_ref(find_entity(ui, root)?))
            .collect(),
        saved_focus: None,
    }
}

/// A menu that gets covered by another keeps its focus, and gets it back once it is on top again. Screens that take no
/// input leave the focus alone.
fn move_focus_to_top(
    before: &[UiScreenLayer],
    after: &mut [UiScreenLayer],
    focus: &mut Option<EntityRef>,
) {
    for layer in after.iter_mut() {
        if let Some(kept) = before.iter().find(|kept| kept.path == layer.path) {
            layer.saved_focus = kept.saved_focus;
        }
    }
    let is_menu = |layer: &&UiScreenLayer| layer.input_mode == UiInputMode::Menu;
    let old_top = before.iter().rfind(is_menu).map(|layer| &layer.path);
    let new_top = after.iter().rfind(is_menu);
    if old_top == new_top.map(|layer| &layer.path) {
        return;
    }
    let restored = new_top.and_then(|top| top.saved_focus);
    if let Some(covered) = after.iter_mut().find(|layer| Some(&layer.path) == old_top) {
        covered.saved_focus = *focus;
    }
    *focus = restored;
}

impl Screens {
    /// `components` are the names of those that a screen file may hold.
    pub fn new(components: Vec<&'static str>) -> Self {
        Self {
            components: components.into_iter().collect(),
            ..Self::default()
        }
    }
    pub fn is_open(&self, path: &str) -> bool {
        self.place_of(path).is_some()
    }
    pub fn place_of(&self, path: &str) -> Option<usize> {
        self.open.iter().position(|screen| screen.path == path)
    }

    /// Replaces the open screens; on an error they stay as they are.
    pub fn show(&mut self, ui: &mut World, next: Vec<Rc<ScreenFile>>) -> Result<()> {
        let mut previews = next.iter().filter_map(|screen| screen.preview_item.clone());
        let preview_item = previews.next();
        if previews.next().is_some() {
            bail!("only one open screen at a time shows a preview_item");
        }
        let scene = merge_scenes(&next);
        let loaded = match &self.scene {
            None => load_scene(ui, &scene),
            Some(shown) => hot_reload_scene(ui, &scene, Some(shown)).map(|_| ()),
        };
        let top = next.last().map_or("(none)", |screen| &screen.path);
        loaded.context(format!("screen '{top}'"))?;

        let mut layers: Vec<_> = next.iter().map(|screen| make_layer(ui, screen)).collect();
        let entries = scene["entities"].elements().iter().enumerate();
        let order = entries.filter_map(|(place, entry)| Some((find_entity(ui, entry)?, place)));
        let order = FileOrder(order.collect());
        if let Some(focus) = ui.resource::<InputFocus>() {
            let mut focused = focus.focused;
            let shown = ui.resource::<UiScreens>();
            let shown = shown.map_or(&[][..], |screens| &screens.layers);
            move_focus_to_top(shown, &mut layers, &mut focused);
            ui.set_resource(InputFocus { focused });
        }
        ui.set_resource(UiScreens { layers });
        ui.set_resource(order);
        let templates = next.iter().flat_map(|screen| &screen.templates);
        let templates: ListTemplates = templates
            .map(|(path, template)| (path.clone(), template.clone()))
            .collect();
        let has_changed = |&(path, old): &(&String, &Rc<Json>)| {
            templates.get(path).is_some_and(|template| template != old)
        };
        let changed = self.templates.iter().filter(has_changed);
        let changed: Vec<_> = changed.map(|(path, _)| path.clone()).collect();
        despawn_rows_of(ui, &changed);
        self.templates = templates;
        self.preview_item = preview_item;
        self.open = next;
        self.scene = Some(scene);
        Ok(())
    }

    pub fn check_styles(&self, styles: &UiStyles) -> Result<()> {
        for screen in &self.open {
            let path = &screen.path;
            check_screen_styles(&screen.scene, styles)
                .context(format!("screen '{path}' with the new styles"))?;
        }
        for (path, template) in &self.templates {
            check_screen_styles(template, styles)
                .context(format!("template '{path}' with the new styles"))?;
        }
        Ok(())
    }
}
