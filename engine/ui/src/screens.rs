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
use plana_world::entity::EntityRef;
use plana_world::scene::hot_reload_scene;
use plana_world::scene::{SCHEMA_VERSION, load_scene};
use plana_world::world::World;

use crate::list::ListTemplates;
use crate::resources::{FileOrder, InputFocus, UiScreenLayer, UiScreens};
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
        || json_object! { "SchemaVersion": SCHEMA_VERSION, "SceneName": "" },
        |screen| screen.scene.clone(),
    );
    let entities = open
        .iter()
        .flat_map(|screen| screen.scene.get("Entities").elements())
        .cloned();
    scene.set("Entities", Json::Array(entities.collect()));
    scene
}

fn find_entity(ui: &World, entry: &Json) -> EntityRef {
    let uuid = Uuid::parse(entry.str_or("Uuid", ""));
    let entity = uuid.and_then(|uuid| ui.entities().find_by_uuid(uuid));
    entity.map_or_else(EntityRef::default, |entity| ui.entities().make_ref(entity))
}

fn make_layer(ui: &World, screen: &ScreenFile) -> UiScreenLayer {
    let entities = screen.scene.get("Entities").elements().iter();
    let roots = entities.filter(|entry| !entry.get("Components").contains(ChildOf::NAME));
    UiScreenLayer {
        path: screen.path.clone(),
        input_mode: screen.input_mode,
        cancel_action: screen.cancel_action,
        roots: roots.map(|root| find_entity(ui, root)).collect(),
        saved_focus: EntityRef::default(),
    }
}

/// A screen that gets covered keeps its focus, and gets it back once it is on top again.
fn move_focus_to_top(before: &[UiScreenLayer], after: &mut [UiScreenLayer], focus: &mut EntityRef) {
    for layer in after.iter_mut() {
        if let Some(kept) = before.iter().find(|kept| kept.path == layer.path) {
            layer.saved_focus = kept.saved_focus;
        }
    }
    let old_top = before.last().map(|layer| &layer.path);
    if old_top == after.last().map(|layer| &layer.path) {
        return;
    }
    if let Some(covered) = after.iter_mut().find(|layer| Some(&layer.path) == old_top) {
        covered.saved_focus = *focus;
    }
    *focus = after
        .last()
        .map_or_else(EntityRef::default, |top| top.saved_focus);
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
            bail!("only one open screen at a time shows a PreviewItem");
        }
        let scene = merge_scenes(&next);
        let loaded = match &self.scene {
            None => load_scene(ui, &scene),
            Some(shown) => hot_reload_scene(ui, &scene, Some(shown)),
        };
        let top = next.last().map_or("(none)", |screen| &screen.path);
        loaded.context(format!("screen '{top}'"))?;

        let mut layers: Vec<_> = next.iter().map(|screen| make_layer(ui, screen)).collect();
        let entries = scene.get("Entities").elements().iter().enumerate();
        let order = entries.map(|(place, entry)| (find_entity(ui, entry).entity, place));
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
        self.templates = templates
            .map(|(path, template)| (path.clone(), template.clone()))
            .collect();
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
