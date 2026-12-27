//! Fields that name another entity: how a row shows the link, and how a person picks one.

use plana_core::json::Json;
use plana_core::reflect::FieldKind;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::entity::EntityId;
use plana_world::links::parse_link;
use plana_world::world::World;

use crate::context::{EditorContext, EditorTask};
use crate::dialogs::{DialogChoice, Picker};
use crate::fields::{FieldOwner, FieldRow, FieldValue, RowSource};
use crate::names::{entity_label, space_words};

/// A link field of the entities that are edited, whose target the person picks.
#[derive(Clone, Debug, PartialEq)]
pub struct LinkField {
    pub entities: Vec<Uuid>,
    pub component: &'static str,
    pub key: &'static str,
    pub is_linked: bool,
}

fn read_link(value: &Json) -> Option<Uuid> {
    value.as_str().and_then(parse_link)
}

/// The entities above it, outermost first, which tells entities of the same name apart.
fn describe_place(world: &World, entity: EntityId) -> String {
    let mut place = String::new();
    let mut next = world.parent_of(entity);
    while let Some(above) = next {
        let label = entity_label(world, above);
        place = if place.is_empty() {
            label
        } else {
            format!("{label} / {place}")
        };
        next = world.parent_of(above);
    }
    place
}

impl LinkField {
    /// `edited` is the same field on each entity.
    pub(crate) fn of(edited: &[FieldValue]) -> Option<Self> {
        let first = edited.first()?;
        let FieldOwner::Component { name, .. } = first.owner else {
            return None;
        };
        let entities = edited.iter().filter_map(|value| match value.owner {
            FieldOwner::Component { entity, .. } => Some(entity),
            FieldOwner::Tuning(_) | FieldOwner::Material(_) | FieldOwner::EffectPart { .. } => None,
        });
        Some(Self {
            entities: entities.collect(),
            component: name,
            key: first.field.key,
            is_linked: edited
                .iter()
                .any(|value| read_link(&value.current).is_some()),
        })
    }
}

impl EditorContext<'_> {
    /// Shows the linked entity's name in the row, or that it is gone.
    pub(crate) fn show_link(&self, row: &mut FieldRow) {
        let RowSource::Value(value) = &row.source else {
            return;
        };
        if value.field.kind != FieldKind::EntityRef {
            return;
        }
        let world = self.world();
        let linked = read_link(&value.current);
        let target = linked.and_then(|linked| world.entities().find_by_uuid(linked));
        let (text, style) = if let Some(target) = target {
            (entity_label(world, target), "editor_body")
        } else if linked.is_some() {
            (self.text("editor.field.missing_entity"), "editor_error")
        } else {
            (self.text("editor.field.no_entity"), "editor_muted")
        };
        row.item.value = text;
        row.item.value_style = StringId::new(style);
    }

    /// Links the field to the entity, or to none.
    pub fn write_link(&mut self, link: &LinkField, target: Option<Uuid>) {
        let target = target.map_or(Json::Null, |target| target.to_string().into());
        let changed = {
            let mut changed = Json::object();
            changed.set(link.key, target);
            changed
        };
        self.as_one_step(|cx| {
            for &entity in &link.entities {
                cx.edit_component(entity, link.component, &changed);
            }
        });
    }

    pub(crate) fn open_link_picker(&mut self, link: Option<LinkField>) {
        let Some(link) = link else {
            return;
        };
        let world = self.world();
        let mut choices = Vec::new();
        for entity in world.entities().all() {
            let uuid = world.entities().uuid(entity).unwrap_or_default();
            // A scene cannot save a link to what the game made.
            if world.is_spawned_at_runtime(entity) || link.entities.contains(&uuid) {
                continue;
            }
            let link = link.clone();
            choices.push(DialogChoice {
                label: entity_label(world, entity),
                detail: describe_place(world, entity),
                tile: None,
                run: Box::new(move |cx, _| cx.write_link(&link, Some(uuid))),
            });
        }
        choices.sort_by(|a, b| a.label.cmp(&b.label));
        let name = link.key.split_once('.').map_or(link.key, |(_, name)| name);
        let field = [("field", space_words(name).into())];
        let picker = Picker {
            title: self.text_with("editor.dialog.pick_entity", field),
            confirm: "editor.dialog.pick",
            choices,
            clear: link.is_linked.then(|| {
                let clear: EditorTask = Box::new(move |cx, _| cx.write_link(&link, None));
                ("editor.dialog.clear_link", clear)
            }),
        };
        self.open_dialog(picker);
    }
}
