use log::warn;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, TypeInfo};
use plana_core::schema_upgrade::current_schema_version;
use plana_core::uuid::Uuid;
use plana_world::NamedEnum;
use plana_world::entity::EntityId;
use plana_world::query::With;
use plana_world::world::World;

use super::{FastRestartRun, SaveScope, Saved, UPGRADE_STEPS};
use crate::game_state::GameState;
use crate::player::Player;

pub fn save_game_to_json(world: &World, scene: &str) -> Result<Json> {
    write_save(world, scene, SaveScope::Game)
}

pub fn fast_restart_to_json(world: &World, scene: &str, run: &FastRestartRun) -> Result<Json> {
    let mut root = write_save(world, scene, SaveScope::FastRestart)?;
    root.set("scope", SaveScope::FastRestart.name());
    run.write(&mut root);
    Ok(root)
}

fn saved_entities(world: &World, scope: SaveScope) -> Vec<EntityId> {
    let mut entities = match scope {
        SaveScope::Game => {
            let marked: Vec<_> = world
                .query_filtered::<EntityId, With<Saved>>()
                .iter()
                .collect();
            world.with_descendants(&marked)
        }
        SaveScope::FastRestart => world.entities().all(),
    };
    entities.sort_by_key(|&entity| world.entities().uuid(entity));
    entities
}

fn write_save(world: &World, scene: &str, scope: SaveScope) -> Result<Json> {
    scope
        .check_scene(scene)
        .context(format!("save: scene '{scene}'"))?;
    let filter = scope.filter();
    let mut resources = world.game_resources_to_json(filter);
    for info in world.game_resource_types() {
        if resources.contains(info.name) {
            fit_to_limits(info, &mut resources[info.name], "the game");
        }
    }
    let mut root = json_object! {
        "schema_version": current_schema_version(UPGRADE_STEPS),
        "scene": scene,
        "game_resources": resources,
    };
    check_finite(&root, "the game")?;
    if let Some(state) = world.resource::<GameState>()
        && let Some(current) = state.current
    {
        root.set("game_state", current.text());
        if scope == SaveScope::FastRestart
            && let Some(pause) = state.pause
        {
            root.set("game_pause", pause.text());
        }
    }
    let saved = saved_entities(world, scope);
    let entities: Vec<_> = saved
        .iter()
        .map(|&entity| entity_to_json(world, entity, filter))
        .collect::<Result<_>>()?;
    let players: Vec<_> = world
        .query::<&Player>()
        .iter()
        .filter_map(|player| {
            let controlled = world.entities().resolve(&player.controlled)?;
            let is_saved = saved.contains(&controlled);
            is_saved.then(|| player_to_json(player, world.entities().expect_uuid(controlled)))
        })
        .collect();
    if !entities.is_empty() {
        root.set("entities", entities);
        root.set("uuid_counter", world.uuid_counter());
    }
    if !players.is_empty() {
        root.set("players", players);
    }
    Ok(root)
}

/// Such a number becomes null in the file, and then the whole save could not be read again.
fn check_finite(saved: &Json, owner: &str) -> Result<()> {
    if let Some(place) = saved.find_not_finite() {
        bail!("save: {place} of {owner} is not a finite number, so nothing was saved");
    }
    Ok(())
}

/// A system may write a value past the limit of its field, which would make the whole save unreadable.
fn fit_to_limits(info: &TypeInfo, values: &mut Json, owner: &str) {
    let changed = info.fit_to_limits(values);
    if !changed.is_empty() {
        warn!(
            "save: {} of {owner} is past the limit of its field; the save holds the limit: {}",
            info.name,
            changed.join(", ")
        );
    }
}

fn entity_to_json(world: &World, entity: EntityId, filter: FieldFilter) -> Result<Json> {
    let mut entry = world.entity_to_json(entity, filter);
    for pool in world.pools_of(entity) {
        if pool.info().saved_in_game
            && let Some(values) = pool.read_json(entity, FieldFilter::All)
        {
            entry
                .entry_object("components")
                .set(pool.info().name, values);
        }
    }
    let owner = format!("'{}'", world.name_of(entity));
    for pool in world.pools_of(entity) {
        let info = pool.info();
        if entry["components"].contains(info.name) {
            fit_to_limits(info, &mut entry["components"][info.name], &owner);
        }
    }
    if world.is_spawned_at_runtime(entity) {
        entry.set("spawned_at_runtime", true);
    }
    check_finite(&entry, &owner)?;
    Ok(entry)
}

fn player_to_json(player: &Player, controlled: Uuid) -> Json {
    let mut entry = json_object! { "controlled": controlled.to_string() };
    if player.person.0 != Uuid::NIL {
        entry.set("person", player.person.to_string());
    }
    if let Some(slot) = player.slot {
        entry.set("slot", slot);
    }
    entry
}
