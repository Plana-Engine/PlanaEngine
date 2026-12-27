//! The section of a component in a list of fields.

use plana_agent::EditSource;
use plana_core::json::Json;
use plana_world::Reflect as _;
use plana_world::components::Name;
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::scene::edits::EditKind;
use plana_world::world::World;

use crate::context::EditorContext;
use crate::fields::{FieldOwner, FieldRow, FieldRows, RowSource, Section, is_shown};
use crate::names::UNSAVED_MARK;

/// False for a component that only holds what the running game computes; agents read that with `entity_inspect`.
pub(crate) fn is_edited_by_people(pool: &dyn AnyPool) -> bool {
    let fields = &pool.info().fields;
    pool.is_editable() && (fields.is_empty() || fields.iter().any(is_shown))
}

/// What the component held before anyone changed the entity: the prefab's values, or else the defaults.
fn read_start_values(world: &World, entity: EntityId, pool: &dyn AnyPool) -> Json {
    let mut values = pool.default_json();
    let of_prefab = || {
        let instance = find_instance_of(world, entity)?;
        let template = world.prefabs.find(&instance.prefab)?;
        let mut parts = template.entities.iter();
        let part = parts.find(|part| Some(part.uuid) == instance.local_uuid)?;
        let root = world.entities().uuid(instance.root)?;
        Some(template.instance_components(world, root, part))
    };
    if let Some(components) = of_prefab() {
        for (key, value) in components.get(pool.info().name).members() {
            values.set(key, value.clone());
        }
    }
    values
}

fn mark_unsaved(cx: &EditorContext, row: &mut FieldRow) {
    let RowSource::Value(value) = &row.source else {
        return;
    };
    let FieldOwner::Component { entity, name } = value.owner else {
        return;
    };
    // Every field of a new entity is unsaved, which its title says once.
    let edits = cx.runtime().scene_edits().find(entity);
    let Some(edits) = edits.filter(|edits| edits.kind != EditKind::Spawned) else {
        return;
    };
    let is_name = name == Name::NAME;
    let is_unsaved = if is_name {
        edits.new_name().is_some()
    } else {
        let changed = edits.changed_fields.get(name);
        changed.is_some_and(|changed| changed.contains(value.field.key))
    };
    if !is_unsaved {
        return;
    }
    let last_editor = cx.commands.undo_stack().find_last_editor(
        cx.runtime(),
        entity,
        (!is_name).then_some(name),
        Some(value.field.key),
    );
    let (mark, tip) = if last_editor.is_some_and(EditSource::is_agent) {
        (" * AI", "editor.details.not_saved_by_ai")
    } else {
        (UNSAVED_MARK, "editor.details.not_saved")
    };
    let tip = cx.text_with(tip, [("tip", row.item.tip.as_str().into())]);
    row.mark_unsaved(mark, tip);
}

pub(crate) fn component_of(world: &World, entity: EntityId, name: &'static str) -> FieldOwner {
    FieldOwner::Component {
        entity: world.entities().uuid(entity).unwrap_or_default(),
        name,
    }
}

/// The section with all that there is to say about each field.
pub(crate) fn add_component_rows(
    cx: &EditorContext,
    rows: &mut FieldRows,
    section: &Section,
    entity: EntityId,
    pool: &dyn AnyPool,
) {
    let first = rows.len();
    let values = cx.read_owner(&section.owner).unwrap_or_default();
    rows.add_section(section, pool.info(), &values);
    let start_values = read_start_values(cx.world(), entity, pool);
    for row in rows.since(first) {
        row.offer_reset(&start_values);
        cx.show_link(row);
        mark_unsaved(cx, row);
    }
}
