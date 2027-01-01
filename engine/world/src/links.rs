//! Finds the links to entities in the JSON of components.

use crate::components::ChildOf;
use crate::entity::EntityId;
use crate::world::World;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldInfo, FieldKind, Reflect as _, TypeInfo};
use plana_core::uuid::Uuid;

/// A link field, a list of links or a map of links.
fn holds_links(field: &FieldInfo) -> bool {
    field.kind == FieldKind::EntityRef || field.element_kind == FieldKind::EntityRef
}

pub(crate) fn is_link_field(source: &World, component: &str, key: &str) -> bool {
    let field = source
        .pool_by_name(component)
        .and_then(|pool| pool.info().find_field(key));
    field.is_some_and(holds_links)
}

/// The UUID that a link names, unless it is unset.
pub fn parse_link(text: &str) -> Option<Uuid> {
    Uuid::parse(text)
}

/// Calls `visit` with the label (`field`, `field[2]`, `field.key`) of every link, and with what stands there.
pub fn visit_links_of(info: &TypeInfo, fields: &mut Json, mut visit: impl FnMut(&str, &mut Json)) {
    for field in info.fields.iter().filter(|field| holds_links(field)) {
        let key = field.key;
        match (field.kind, fields.get_mut(key)) {
            (FieldKind::EntityRef, Some(link)) => visit(key, link),
            (FieldKind::Array, Some(Json::Array(links))) => {
                for (index, link) in links.iter_mut().enumerate() {
                    visit(&format!("{key}[{index}]"), link);
                }
            }
            (FieldKind::Object, Some(Json::Object(links))) => {
                links
                    .iter_mut()
                    .for_each(|(name, link)| visit(&format!("{key}.{name}"), link));
            }
            // Missing, or refused when the field is read.
            _ => {}
        }
    }
}

/// The same for `{component name: fields}`; `visit` also gets the component's name.
pub fn visit_links(
    source: &World,
    components: &mut Json,
    mut visit: impl FnMut(&str, &str, &mut Json),
) {
    let Json::Object(components) = components else {
        return;
    };
    for (component, fields) in components {
        if let Some(pool) = source.pool_by_name(component) {
            visit_links_of(pool.info(), fields, |label, link| {
                visit(component, label, link);
            });
        }
    }
}

/// A saved field of a living entity that names an entity.
pub struct FoundLink {
    pub entity: EntityId,
    /// `Component.Field`, with the place in a list or map: `SequencePlayer.Bindings.Performer`.
    pub field: String,
}

/// The saved links to any of `targets`, by component and entity. Without `ChildOf`: children go with their parent.
pub fn find_links_to(world: &World, targets: &[Uuid]) -> Vec<FoundLink> {
    let mut found = Vec::new();
    for info in world.component_types() {
        let can_break = !info.runtime_only && info.name != ChildOf::NAME;
        if !can_break || !info.fields.iter().any(holds_links) {
            continue;
        }
        let Some(pool) = world.pool_by_name(info.name) else {
            continue;
        };
        for entity in pool.members().iter() {
            let mut fields = pool
                .read_json(entity, FieldFilter::Saved)
                .unwrap_or_default();
            visit_links_of(info, &mut fields, |label, link| {
                let target = link.as_str().and_then(parse_link);
                if target.is_some_and(|target| targets.contains(&target)) {
                    let field = format!("{}.{label}", info.name);
                    found.push(FoundLink { entity, field });
                }
            });
        }
    }
    found
}

/// Calls `change` with the component, the label and the text of every link in `{component name: fields}`, and writes
/// what it returns.
pub(crate) fn change_links(
    source: &World,
    components: &mut Json,
    mut change: impl FnMut(&str, &str, &str) -> Option<String>,
) {
    visit_links(source, components, |component, label, link| {
        if let Some(text) = link
            .as_str()
            .and_then(|text| change(component, label, text))
        {
            *link = Json::from(text);
        }
    });
}

/// The parent in the `ChildOf` of a file's entity entry.
pub(crate) fn parent_of_entry(entry: &Json) -> Option<Uuid> {
    parse_link(entry["components"]["ChildOf"].str_or("parent", ""))
}

pub fn uuid_of_entry(entry: &Json) -> Option<Uuid> {
    parse_link(entry.str_or("uuid", ""))
}

/// The patch that turns the component's `old` fields into `new`: a field that `new` left out goes back to its default.
pub(crate) fn find_changed_fields(source: &World, component: &str, old: &Json, new: &Json) -> Json {
    let mut changed = Json::object();
    for (key, value) in new.members() {
        if old.get(key) != Some(value) {
            changed.set(key, value.clone());
        }
    }
    if let Some(pool) = source.pool_by_name(component) {
        for (key, value) in pool.default_json().members() {
            if old.contains(key) && !new.contains(key) {
                changed.set(key, value.clone());
            }
        }
    }
    changed
}

/// Takes out of `patch` the components that the `old` file has and the game took from the live entity since: they stay
/// away, and a patch holds only the fields that changed.
pub(crate) fn leave_out_removed_components(
    live: &World,
    entity: EntityId,
    old: &Json,
    patch: &mut Json,
) {
    let is_removed = |name: &str| {
        let pool = live.pool_by_name(name);
        old.contains(name) && pool.is_some_and(|pool| !pool.contains(entity))
    };
    let removed: Vec<_> = (patch.members().keys().filter(|name| is_removed(name)))
        .cloned()
        .collect();
    for name in removed {
        patch.remove(&name);
    }
}

/// What turns the `old` components into the `new` ones: a patch, and the names of those that go.
pub(crate) fn find_component_changes(
    source: &World,
    old: &Json,
    new: &Json,
) -> (Json, Vec<String>) {
    let mut patch = Json::object();
    for (name, fields) in new.members() {
        match old.get(name) {
            None => patch.set(name, fields.clone()),
            Some(old_fields) => {
                let changed = find_changed_fields(source, name, old_fields, fields);
                if !changed.is_empty() {
                    patch.set(name, changed);
                }
            }
        }
    }
    let removed = old
        .members()
        .keys()
        .filter(|name| !new.contains(name))
        .cloned()
        .collect();
    (patch, removed)
}
