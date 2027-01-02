use crate::components::Name;
use crate::entity::EntityId;
use crate::links::{find_component_changes, leave_out_removed_components};
use crate::world::World;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;

/// Makes in `live` the change that turns the scene `from` into the scene `to`; what the game did in `live` since stays.
/// Entities are matched by UUID. Returns the entities whose `Transform` it wrote.
pub fn apply_world_difference(live: &mut World, from: &World, to: &World) -> Result<Vec<EntityId>> {
    let uuids_of = |world: &World| -> Vec<Uuid> {
        world
            .entities()
            .all()
            .into_iter()
            .filter_map(|entity| world.entities().uuid(entity))
            .collect()
    };
    let json_of = |world: &World, uuid| {
        let entity = world.entities().find_by_uuid(uuid)?;
        Some(world.entity_to_json(entity, FieldFilter::Saved))
    };
    let new_uuids = uuids_of(to);
    // All of them first: a new entity can hang under another one.
    for &uuid in &new_uuids {
        let is_new = from.entities().find_by_uuid(uuid).is_none()
            && live.entities().find_by_uuid(uuid).is_none();
        let Some(added) = to.entities().find_by_uuid(uuid).filter(|_| is_new) else {
            continue;
        };
        if live.spawn_with_uuid(to.name_of(added), uuid).is_none() {
            return Err(Error::new(
                ErrorCode::Internal,
                format!("could not create entity {uuid}"),
            ));
        }
    }
    let mut moved = Vec::new();
    for uuid in new_uuids {
        let (Some(target), Some(new)) = (live.entities().find_by_uuid(uuid), json_of(to, uuid))
        else {
            continue;
        };
        let old = json_of(from, uuid);
        let old_components = old
            .as_ref()
            .map(|old| &old["components"])
            .cloned()
            .unwrap_or_default();
        let (mut changed, removed) =
            find_component_changes(live, &old_components, &new["components"]);
        leave_out_removed_components(live, target, &old_components, &mut changed);
        live.patch_components_json(target, &changed, FieldFilter::Saved)?;
        live.remove_components_by_name(target, &removed)?;
        let name = new.str_or("name", "");
        if old.is_some_and(|old| old.str_or("name", "") != name) {
            live.insert(
                target,
                Name {
                    name: name.to_owned(),
                },
            );
        }
        if let Some(prefab) = to
            .entities()
            .find_by_uuid(uuid)
            .and_then(|id| to.get::<crate::prefab::Prefab>(id))
            && let Some(live_prefab) = live.get_mut::<crate::prefab::Prefab>(target)
        {
            live_prefab.placement = prefab.placement;
        }
        if changed.contains("Transform") {
            moved.push(target);
        }
    }
    for uuid in uuids_of(from) {
        if to.entities().find_by_uuid(uuid).is_none()
            && let Some(gone) = live.entities().find_by_uuid(uuid)
        {
            live.despawn(gone);
        }
    }
    live.sync_transforms();
    moved.retain(|&entity| live.entities().is_alive(entity));
    Ok(moved)
}
