//! Writes the game's values into the nodes that name them.

use std::rc::Rc;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldInfo, FieldKind, FieldValue, Reflect, TypeInfo};
use plana_core::string_id::StringId;
use plana_world::entity::EntityId;
use plana_world::input::InputPrompts;
use plana_world::query::Query;
use plana_world::view_model::{ShownField, ShownViewModel};
use plana_world::world::World;
use rustc_hash::FxHashMap;

use crate::binding::{UiBindSource, UiBindTarget, UiBinding};
use crate::bound_field::is_text;
use crate::components::{ImageNode, InputPrompt, Text, UiBind};
use crate::links::{Links, ancestry};

/// What a frame reads from the game, each value once.
pub(crate) struct GameValues<'g> {
    pub game: &'g World,
    /// Stands in for the list item of a template that is opened alone.
    pub preview_item: Option<Rc<Json>>,
    /// The items of the rows that show.
    pub row_items: FxHashMap<EntityId, Rc<Json>>,
    fields: FxHashMap<UiBindSource, Option<Rc<Json>>>,
    /// Those that something on the open screens binds.
    view_models: FxHashMap<StringId, Option<ShownViewModel>>,
}

impl<'g> GameValues<'g> {
    pub fn new(game: &'g World, preview_item: Option<Rc<Json>>) -> Self {
        Self {
            game,
            preview_item,
            row_items: FxHashMap::default(),
            fields: FxHashMap::default(),
            view_models: FxHashMap::default(),
        }
    }

    pub fn find_field(&mut self, source: &UiBindSource) -> Option<ShownField<'g>> {
        let (game, name) = (self.game, source.resource);
        let made = &mut self.view_models;
        let make = || {
            made.entry(name)
                .or_insert_with(|| game.make_view_model(name.text()))
                .clone()
        };
        game.find_shown_field(name.text(), &source.field, make)
    }

    fn game_value(&mut self, source: &UiBindSource) -> Option<Rc<Json>> {
        if let Some(known) = self.fields.get(source) {
            return known.clone();
        }
        let value = self.find_field(source).map(|field| Rc::new(field.read()));
        self.fields.insert(source.clone(), value.clone());
        value
    }

    /// The list item that an entity shows, given the entity and everything it is in.
    pub fn item_of(&self, mut ancestry: impl Iterator<Item = EntityId>) -> Option<&Rc<Json>> {
        ancestry
            .find_map(|at| self.row_items.get(&at))
            .or(self.preview_item.as_ref())
    }
}

/// What the items of a list are.
#[derive(Clone, Copy)]
pub(crate) struct ItemKind {
    pub kind: FieldKind,
    /// `None` when the fields are known only once an item is read: a preview item, or an item that holds any JSON.
    pub fields: Option<&'static TypeInfo>,
}

impl ItemKind {
    pub fn of_list(list: &FieldInfo) -> Self {
        Self {
            kind: list.element_kind,
            fields: (list.element_type)(),
        }
    }
}

impl UiBindTarget {
    fn component(&self) -> &'static str {
        match self {
            Self::TextArg(_) => Text::NAME,
            Self::Field(field) => field.component,
        }
    }

    fn takes(&self, kind: FieldKind) -> bool {
        // An object without a described type can hold any kind, which is known only when it is read.
        if kind == FieldKind::Object {
            return true;
        }
        match self {
            Self::TextArg(_) => {
                is_text(kind)
                    || kind.is_number()
                    || matches!(kind, FieldKind::Bool | FieldKind::Enum)
            }
            Self::Field(field) => field.takes(kind),
        }
    }

    fn write(&self, ui: &mut World, entity: EntityId, value: &Json) {
        match self {
            Self::TextArg(name) => write_text_arg(ui, entity, name, value),
            Self::Field(field) => field.write(ui, entity, value),
        }
    }
}

fn write_text_arg(ui: &mut World, entity: EntityId, name: &str, value: &Json) {
    let is_scalar = value.is_string() || value.is_number() || value.as_bool().is_some();
    if is_scalar
        && let Some(text) = ui.get_mut::<Text>(entity)
        && text.args.0.get(name) != Some(value)
    {
        text.args.set(name, value.clone());
    }
}

pub(crate) fn apply_bindings(ui: &mut World, values: &mut GameValues) {
    let mut bound: Vec<(EntityId, UiBindTarget, Rc<Json>)> = Vec::new();
    let (links, bindings) = ui.split::<(Links, Query<(EntityId, &UiBind)>)>();
    for (entity, bind) in &bindings {
        for UiBinding { to, from } in &bind.bindings {
            let value = if from.is_item() {
                let item = values.item_of(links.ancestry(entity));
                if from.field.is_empty() {
                    item.cloned()
                } else {
                    item.and_then(|item| item.get(&from.field))
                        .map(|field| Rc::new(field.clone()))
                }
            } else {
                values.game_value(from)
            };
            if let Some(value) = value {
                bound.push((entity, to.clone(), value));
            }
        }
    }
    for (entity, target, value) in bound {
        target.write(ui, entity, &value);
    }
}

pub(crate) fn show_input_prompts(ui: &mut World, game: &World) {
    let prompts = game.resource::<InputPrompts>();
    let mut nodes = ui.split::<Query<(&InputPrompt, &mut ImageNode)>>();
    for (prompt, node) in &mut nodes {
        let found = prompts.and_then(|prompts| prompts.action_images.get(&prompt.action));
        let wanted = found.map_or("", |image| image.as_str());
        if node.image != wanted {
            wanted.clone_into(&mut node.image);
        }
    }
}

/// `item` is what the list items are where the screen file is a template of a list.
fn find_source_kind(
    source: &UiBindSource,
    game: Option<&World>,
    item: Option<&ItemKind>,
) -> Result<FieldKind> {
    if !source.is_item() {
        let Some(game) = game else {
            bail!("source '{source}': no game runs that could have it");
        };
        let Some(found) = game.shown_field_info(source.resource.text(), &source.field) else {
            bail!("source '{source}': the game has no ViewModel or resource with such a field");
        };
        return Ok(found.kind);
    }
    let Some(item) = item else {
        bail!("source '{source}' names a list item outside a UiList template");
    };
    if source.field.is_empty() {
        return Ok(item.kind);
    }
    if item.kind != FieldKind::Object {
        bail!("source '{source}': the list's items are not objects");
    }
    let Some(fields) = item.fields else {
        return Ok(FieldKind::Object);
    };
    let Some(field) = fields.find_field(&source.field) else {
        bail!("source '{source}': a {} has no such field", fields.name);
    };
    Ok(field.kind)
}

/// `components` are those of one entity in a screen file.
pub(crate) fn check_entity_bindings(
    components: &Json,
    game: Option<&World>,
    item: Option<&ItemKind>,
) -> Result<()> {
    let Some(bind) = components.get(UiBind::NAME) else {
        return Ok(());
    };
    let bindings = bind
        .get("bindings")
        .map(|bindings| Vec::<UiBinding>::from_json(bindings, FieldFilter::All))
        .transpose()
        .map_err(|error| error.context("UiBind"))?;
    for UiBinding { to, from } in bindings.unwrap_or_default() {
        let component = to.component();
        if !components.contains(component) {
            bail!("UiBind writes {component}, which this entity does not have");
        }
        let kind = find_source_kind(&from, game, item).map_err(|error| error.context("UiBind"))?;
        if !to.takes(kind) {
            bail!("UiBind: source '{from}' is a {kind:?}, which its target {to} cannot take");
        }
    }
    Ok(())
}

/// The item that `entity` of the UI shows.
pub(crate) fn item_shown_by<'v>(
    ui: &World,
    values: &'v GameValues,
    entity: EntityId,
) -> Option<&'v Rc<Json>> {
    values.item_of(ancestry(ui, entity))
}
