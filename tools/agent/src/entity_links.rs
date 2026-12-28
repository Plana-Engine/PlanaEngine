//! Links to entities as tools show and take them: with the name of the entity, or by it.

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, TypeInfo};
use plana_core::uuid::{NIL_TEXT, Uuid};
use plana_world::entity::EntityId;
use plana_world::links::{parse_link, visit_links, visit_links_of};
use plana_world::world::World;

fn show_link(world: &World, link: &mut Json) {
    let Some(uuid) = link.as_str().and_then(parse_link) else {
        *link = Json::Null;
        return;
    };
    *link = if let Some(entity) = world.entities().find_by_uuid(uuid) {
        json_object! { "uuid": uuid.to_string(), "name": world.name_of(entity) }
    } else {
        json_object! { "uuid": uuid.to_string(), "missing": true }
    };
}

/// Every link in the fields becomes `{Uuid, Name}`, `{Uuid, Missing: true}` when its entity is gone, or null.
pub fn show_links_of(world: &World, info: &TypeInfo, fields: &mut Json) {
    visit_links_of(info, fields, |_, link| show_link(world, link));
}

/// The entity with all of its components, its links shown as in `show_links_of`.
pub fn describe_entity(world: &World, entity: EntityId) -> Json {
    let mut described = world.entity_to_json(entity, FieldFilter::All);
    visit_links(world, &mut described["components"], |_, _, link| {
        show_link(world, link);
    });
    described
}

fn find_only_entity_named(world: &World, name: &str) -> Result<Uuid> {
    const MOST_LISTED: usize = 8;
    let entities = world.entities();
    let found: Vec<_> = entities
        .all()
        .into_iter()
        .filter(|&entity| !name.is_empty() && world.name_of(entity) == name)
        .filter_map(|entity| entities.uuid(entity))
        .collect();
    match found.as_slice() {
        [only] => Ok(*only),
        [] => bail!(
            "'{name}' is neither a uuid nor the name of an entity (world_query name_contains finds names)"
        ),
        several => {
            let listed: Vec<_> = several
                .iter()
                .take(MOST_LISTED)
                .map(Uuid::to_string)
                .collect();
            let rest = if several.len() > MOST_LISTED {
                ", ..."
            } else {
                ""
            };
            bail!(
                "{} entities are named '{name}'; give the uuid of one: {}{rest}",
                several.len(),
                listed.join(", ")
            )
        }
    }
}

/// `None` for a link that is unset.
pub fn read_link(world: &World, asked: &Json) -> Result<Option<Uuid>> {
    if asked.is_null() {
        return Ok(None);
    }
    let target = if asked.is_object() {
        &asked["uuid"]
    } else {
        asked
    };
    let Some(text) = target.as_str() else {
        bail!(
            "expected an entity: its name, its uuid, {{Uuid}} as world_query shows it, or null for none"
        );
    };
    if Uuid::is_written_as(text) {
        return Ok(Uuid::parse(text));
    }
    find_only_entity_named(world, text).map(Some)
}

/// Writes the link as the world reads it.
fn resolve_link(world: &World, link: &mut Json) -> Result<()> {
    let uuid = read_link(world, link)?;
    *link = Json::from(uuid.map_or_else(|| NIL_TEXT.to_owned(), |uuid| uuid.to_string()));
    Ok(())
}

pub fn resolve_links_of(world: &World, info: &TypeInfo, mut fields: Json) -> Result<Json> {
    let mut resolved = Ok(());
    visit_links_of(info, &mut fields, |label, link| {
        if resolved.is_ok() {
            resolved = resolve_link(world, link).context(label);
        }
    });
    resolved.map(|()| fields)
}

pub fn resolve_links(world: &World, mut components: Json) -> Result<Json> {
    let mut resolved = Ok(());
    visit_links(world, &mut components, |component, label, link| {
        if resolved.is_ok() {
            resolved = resolve_link(world, link).context(format!("{component}.{label}"));
        }
    });
    resolved.map(|()| components)
}

/// The living entity that a command is about, by its UUID or by a name only it has.
pub fn find_target(world: &World, name_or_uuid: &str) -> Result<EntityId> {
    if name_or_uuid.is_empty() {
        bail!("'uuid' is empty; give the entity's uuid or name");
    }
    let uuid = read_link(world, &Json::from(name_or_uuid))?;
    let found = uuid.and_then(|uuid| world.entities().find_by_uuid(uuid));
    found.ok_or_else(|| {
        let message = format!("no alive entity found for uuid '{name_or_uuid}'");
        Error::new(ErrorCode::NotFound, message)
    })
}
