use std::collections::BTreeSet;

use plana_core::asset_path::ScenePath;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::person_id::PersonId;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::FieldFilter;
use plana_core::schema_upgrade::{SchemaUpgradeStep, upgrade_schema_version};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::NamedEnum;
use plana_world::world::World;

use super::dropping::drop_unknown;
use super::{FastRestartRun, SaveContents, SaveScope, SavedEntity, SavedPlayer, UPGRADE_STEPS};
use crate::game_state::GameState;
use crate::player::MAX_PLAYER_SLOTS;

/// Reads a save for `world`, which it only looks at: the caller puts the contents into it.
pub fn save_game_from_json(root: Json, world: &World, scope: SaveScope) -> Result<SaveContents> {
    save_game_from_json_with(root, world, scope, UPGRADE_STEPS)
}

pub fn save_game_from_json_with(
    mut root: Json,
    world: &World,
    scope: SaveScope,
    upgrade_steps: &[SchemaUpgradeStep],
) -> Result<SaveContents> {
    upgrade_schema_version(&mut root, upgrade_steps).context("save")?;
    let is_fast_restart = root.str_or("scope", "") == SaveScope::FastRestart.name();
    if is_fast_restart != (scope == SaveScope::FastRestart) {
        bail!("save.scope: expected a {} file", scope.name());
    }
    let dropped = match scope {
        SaveScope::Game => Vec::new(),
        SaveScope::FastRestart => drop_unknown(&mut root, world),
    };
    read_object(&root, "save", |reader| {
        let contents = read_contents(reader, world, scope)?;
        Ok(SaveContents {
            dropped,
            ..contents
        })
    })
}

fn read_contents(
    reader: &JsonObjectReader,
    world: &World,
    scope: SaveScope,
) -> Result<SaveContents> {
    let mut contents = SaveContents {
        scope,
        uuid_counter: reader.get_or_default("uuid_counter")?,
        ..SaveContents::default()
    };
    reader.skip("schema_version");
    if scope == SaveScope::FastRestart {
        reader.skip("scope");
        let pause: String = reader.get_or_default("game_pause")?;
        contents.game_pause = StringId::named(&pause);
        contents.run = FastRestartRun::read(reader)?;
    }

    let scene: String = reader.required("scene")?;
    scope
        .check_scene(&scene)
        .context(format!("save.scene '{scene}'"))?;
    contents.scene = (!scene.is_empty()).then(|| ScenePath::from_text(scene));
    let state: String = reader.get_or_default("game_state")?;
    contents.game_state = StringId::named(&state);
    if contents
        .game_state
        .is_some_and(|state| !has_state(world, state))
    {
        bail!("save.game_state: '{state}' is not a state of this game");
    }
    let resources = reader.find("game_resources").cloned();
    contents.game_resources = world
        .read_game_resources(&resources.unwrap_or_else(Json::object), scope.filter())
        .context("save")?;
    contents.entities = reader.array("entities", |entity| read_entity(entity, world, scope))?;
    check_entities(&contents.entities, world, scope)?;
    contents.players = read_players(reader, &contents.entities)?;
    Ok(contents)
}

pub(super) fn has_state(world: &World, state: StringId) -> bool {
    world
        .resource::<GameState>()
        .is_some_and(|states| states.has(state))
}

fn read_uuid(reader: &JsonObjectReader, key: &str) -> Result<Uuid> {
    let text: String = reader.required(key)?;
    Uuid::parse(&text).ok_or_else(|| reader.error(key, format!("'{text}' is not a Uuid")))
}

fn read_entity(reader: &JsonObjectReader, world: &World, scope: SaveScope) -> Result<SavedEntity> {
    let mut entity = SavedEntity {
        uuid: read_uuid(reader, "uuid")?,
        name: reader.get_or_default("name")?,
        components: Json::object(),
        engine_state: Json::object(),
        spawned_at_runtime: reader.get_or_default("spawned_at_runtime")?,
    };
    let Some(components) = reader.find("components") else {
        return Ok(entity);
    };
    if !components.is_object() {
        return Err(reader.error("components", "must be an object"));
    }
    for (name, fields) in components.members() {
        let pool = world
            .pool_by_name(name)
            .filter(|&pool| scope.keeps_engine_state(pool));
        if let Some(pool) = pool {
            pool.patched(None, fields, FieldFilter::All)
                .map_err(|error| reader.error("components", error))?;
            entity.engine_state.set(name, fields.clone());
        } else {
            entity.components.set(name, fields.clone());
        }
    }
    Ok(entity)
}

/// Whether a world takes these entities, tried in a world of its own.
fn check_entities(entities: &[SavedEntity], world: &World, scope: SaveScope) -> Result<()> {
    let mut staging = World::new(world.entities().seed());
    world.register_components_in(&mut staging);
    staging.prefabs = world.prefabs.clone();
    for (index, entity) in entities.iter().enumerate() {
        let path = format!("save.entities[{index}]");
        let Some(staged) = staging.spawn_with_uuid(&entity.name, entity.uuid) else {
            bail!("{path}: Uuid {} is saved twice", entity.uuid);
        };
        staging
            .patch_components_json(staged, &entity.components, scope.filter())
            .map_err(|error| Error::invalid(format!("{path}: {error}")))?;
    }
    staging
        .check_all_rules()
        .context("save.entities break component rules")
}

fn read_players(save: &JsonObjectReader, entities: &[SavedEntity]) -> Result<Vec<SavedPlayer>> {
    let mut persons = BTreeSet::new();
    let mut slots = BTreeSet::new();
    save.array("players", |reader| {
        let person: String = reader.get_or_default("person")?;
        let slot: Option<u32> = reader.get_nullable("slot")?;
        if person.is_empty() && slot.is_none() {
            return Err(reader.error("slot", "needs a person or a slot"));
        }
        if let Some(slot) = slot
            && (slot as usize >= MAX_PLAYER_SLOTS || !slots.insert(slot))
        {
            let problem = format!("{slot} is not a free slot below {MAX_PLAYER_SLOTS}");
            return Err(reader.error("slot", problem));
        }
        let person = if person.is_empty() {
            None
        } else {
            let not_a_person =
                || reader.error("person", format!("'{person}' is not a person's Uuid"));
            Some(PersonId::parse(&person).ok_or_else(not_a_person)?)
        };
        if let Some(person) = person
            && !persons.insert(person.to_string())
        {
            return Err(reader.error("person", format!("{person} is saved twice")));
        }
        let controlled = read_uuid(reader, "controlled")?;
        if entities.iter().all(|entity| entity.uuid != controlled) {
            return Err(reader.error("controlled", format!("{controlled} is not a saved entity")));
        }
        Ok(SavedPlayer {
            person,
            slot,
            controlled,
        })
    })
}
