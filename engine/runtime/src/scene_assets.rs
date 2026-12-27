//! What the entities of a scene name.

use std::collections::BTreeSet;

use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_world::world::World;

fn collect_paths(value: &Json, paths: &mut BTreeSet<String>) {
    if let Some(text) = value.as_str()
        && (text.starts_with("engine://") || text.starts_with("game://"))
    {
        paths.insert(text.to_owned());
    }
    for element in value.elements() {
        collect_paths(element, paths);
    }
    for member in value.members().values() {
        collect_paths(member, paths);
    }
}

/// The content files that stand in the components, in order.
pub fn list_named_files(world: &World) -> Vec<String> {
    let mut paths = BTreeSet::new();
    for entity in world.entities().all() {
        collect_paths(
            &world.entity_to_json(entity, FieldFilter::Saved),
            &mut paths,
        );
    }
    paths.into_iter().collect()
}
