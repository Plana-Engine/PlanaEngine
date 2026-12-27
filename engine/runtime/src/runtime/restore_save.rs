use std::collections::BTreeSet;

use log::error;
use plana_core::error::{Error, Result};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_gameplay::game_state::GameState;
use plana_gameplay::save_game::{SaveContents, SaveScope, Saved, SavedEntity};
use plana_world::components::{Name, RUNTIME_WRITE};
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::players::{LocalPersons, restore_players};

/// The entities that a save of this scope speaks for: those it does not hold are gone.
fn covered_entities(world: &World, scope: SaveScope) -> Vec<EntityId> {
    match scope {
        SaveScope::Game => {
            let marked = world.query::<(EntityId, &Saved)>();
            let roots: Vec<_> = marked.iter().map(|(entity, _)| entity).collect();
            world.with_descendants(&roots)
        }
        SaveScope::FastRestart => world.entities().all(),
    }
}

fn restore_entity(world: &mut World, saved: &SavedEntity, scope: SaveScope) -> Result<()> {
    let entity = if let Some(entity) = world.entities().find_by_uuid(saved.uuid) {
        let current = world.entity_to_json(entity, FieldFilter::Saved);
        let is_removable = |name: &&String| {
            let name = std::slice::from_ref(*name);
            world.check_components_removable(name).is_ok()
        };
        let not_saved: Vec<String> = current
            .get("Components")
            .members()
            .keys()
            .filter(|name| !saved.components.contains(name))
            .filter(is_removable)
            .cloned()
            .collect();
        world.remove_components_by_name(entity, &not_saved)?;
        entity
    } else {
        let spawned = if saved.spawned_at_runtime {
            world.spawn_at_runtime(&RUNTIME_WRITE, &saved.name, saved.uuid)
        } else {
            world.spawn_with_uuid(&saved.name, saved.uuid)
        };
        spawned.ok_or_else(|| Error::invalid("its UUID is not valid"))?
    };
    world.patch_components_json(entity, &saved.components, scope.filter())?;
    if scope == SaveScope::FastRestart
        && let Some(name) = world.get_mut::<Name>(entity)
    {
        name.name.clone_from(&saved.name);
    }
    world.restore_engine_state_json(entity, &saved.engine_state)
}

pub(super) fn restore_save(world: &mut World, save: SaveContents, persons: &LocalPersons) {
    for set in save.game_resources {
        set(world);
    }
    let saved: BTreeSet<Uuid> = save.entities.iter().map(|entity| entity.uuid).collect();
    for entity in covered_entities(world, save.scope) {
        let uuid = world.entities().uuid(entity);
        if uuid.is_some_and(|uuid| !saved.contains(&uuid)) {
            world.despawn(entity);
        }
    }
    for entity in &save.entities {
        if let Err(error) = restore_entity(world, entity, save.scope) {
            error!("Save game entity {}: {}", entity.uuid, error.message);
        }
    }
    if !save.entities.is_empty() {
        world.set_uuid_counter(save.uuid_counter);
    }
    restore_players(world, &save.players, persons);
    if save.scope == SaveScope::FastRestart
        && let Some(current) = save.game_state
        && let Some(state) = world.resource_mut::<GameState>()
    {
        state.current = current;
        state.pause = save.game_pause.unwrap_or_default();
    }
    world.sync_transforms();
}
