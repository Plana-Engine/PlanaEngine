use log::info;
use plana_asset::builtin_primitives::BUILTIN_MESH_PATHS;
use plana_core::asset_path::{Prefab, PrefabPath, check_form};
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldValue, Reflect};
use plana_core::uuid::Uuid;
use plana_world::components::{GlobalTransform, Name};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::links::find_links_to;
use plana_world::prefab::authoring::{EntityCopies, find_instance_of};
use plana_world::prefab::{PendingSpawn, SpawnOptions};
use plana_world::world::World;

use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::entity_links::{describe_entity, find_target, read_link, resolve_links};
use crate::world_editor::{EntityChanges, PlaceUnderNewParent, WorldEditor};

pub fn commands(world: &World) -> Vec<EditorCommand> {
    let mut components = Json::object();
    for kind in world.component_types() {
        let pool = world.pool_by_name(kind.name);
        if kind.name != Name::NAME && pool.is_some_and(plana_world::pool::AnyPool::is_editable) {
            components.set(kind.name, json_object! { "type": "object" });
        }
    }
    let components = json_object! {
        "type": "object", "properties": components, "additionalProperties": false,
    };
    vec![
        EditorCommand::query(
            "entity_local_to_world",
            "Turn points given in an anchor entity's own space into world values to put into entity_spawn, \
             prefab_spawn or entity_patch as they are: 'in front of X by 2 m' is position [0, 0, -2] (the anchor \
             faces local -Z, right is +X, up is +Y). Uses the anchor's whole world rotation (a tilted camera's front \
             is where it looks) and never its scale: offsets are meters. Rotation [pitch, yaw, roll] in degrees turns \
             a point relative to the anchor (left out: the anchor's own)",
            local_to_world,
        ),
        EditorCommand::edit(
            "entity_spawn",
            "Spawn an entity in the world with declarative components (their fields: world_query schemas \
             [\"PointLight\"]). Axes: right-handed, +Y up, meters; every entity (cameras too) faces local -Z, right is \
             local +X. look_at turns local -Z toward the point. To place it relative to another entity, get the world \
             position and rotation from entity_local_to_world. placement_problems in the result, here and from \
             prefab_spawn and entity_patch, says what it floats above or overlaps; leave it when that is meant (a \
             bird, a rock in the ground)",
            spawn,
        )
        .with_parameter_schema("components", components.clone())
        .with_parameter_schema(
            "primitive",
            json_object! { "type": "string", "enum": BUILTIN_MESH_PATHS.to_vec() },
        ),
        EditorCommand::edit(
            "entity_patch",
            "Modify an existing entity (partial field patch; world_query schemas [\"PointLight\"] shows a component's \
             fields). Removing an entity is entity_despawn. Axes: right-handed, +Y up, meters; every entity (cameras \
             too) faces local -Z, right is local +X. look_at turns local -Z toward the point. In a list of numbers null \
             keeps the number it has: position [5, null, null] moves only along X",
            patch,
        )
        .with_parameter_schema("components", components),
        EditorCommand::edit(
            "entity_duplicate",
            "Copy an entity with its children, in the same place and under the same parent; links between them point \
             to the copies, and a copied prefab instance stays an instance. Entities that link to each other are \
             copied in one call (with_uuids). Returns the copy's root, with every new uuid in entity_uuids",
            duplicate,
        ),
        EditorCommand::edit(
            "entity_paste",
            "Make new entities of ones that were copied in the Editor before, here or in another scene; links that \
             lead to nothing here are cleared. For a copy inside the open scene use entity_duplicate",
            paste,
        ),
        EditorCommand::edit(
            "entity_despawn",
            "Despawn an entity with its children (entities whose ChildOf chain leads to it); returns every removed \
             uuid in despawned_uuids. broken_links is there only when fields of other entities still name one of \
             them: the entity (uuid, name) and the field of each, to point elsewhere or clear if that was not meant",
            despawn,
        ),
        EditorCommand::edit(
            "prefab_spawn",
            "Spawn a whole prefab instance (engine:// or game://prefabs/<name>.prefab.json) in the world. The file and \
             every instance uuid are checked first; on any error nothing is spawned. Returns the root entity and \
             entity_uuids of the instance. look_at turns the root's local -Z toward the point. Parent (an entity's name \
             or uuid) attaches the root to that entity; position is then relative to it and look_at is refused. To \
             place it relative to an entity without attaching it, get the world position from entity_local_to_world",
            spawn_prefab,
        ),
        EditorCommand::edit(
            "prefab_create",
            "Save an entity and its children as a new prefab file (engine:// or game://prefabs/<name>.prefab.json; an \
             existing file is refused) and turn them into an instance of it: the root keeps its uuid, name, placement \
             and parent, the children get prefab instance uuids, and links to them from other entities follow. \
             Entities already in a prefab instance, or links to entities outside the selection, are refused. Writes \
             the file right away; the scene records the instance root for scene_save",
            create_prefab,
        ),
        EditorCommand::edit(
            "prefab_unpack",
            "Turn a prefab instance into plain entities of the scene: they keep their values and uuids, and later \
             changes of the prefab no longer reach them",
            unpack_prefab,
        ),
        EditorCommand::edit(
            "prefab_create_variant",
            "Create a prefab file that takes everything from a base prefab and holds only what differs, such as an \
             enemy with other health and color; later changes of the base reach it. An existing file is refused. To \
             change the variant, scene_load it, edit it as any prefab and scene_save: only the differences are \
             written. Spawn it with prefab_spawn. For something with other parts and behavior, make a prefab of its \
             own instead",
            create_variant,
        ),
    ]
}

fn uuids(world: &World, entities: &[EntityId]) -> Vec<String> {
    let uuids = entities.iter().map(|&entity| uuid_text(world, entity));
    uuids.collect()
}
fn uuid_text(world: &World, entity: EntityId) -> String {
    let uuid = world.entities().expect_uuid(entity);
    uuid.to_string()
}

/// The root of an instance, then its parts.
fn instance_uuids(world: &World, root: EntityId) -> Vec<String> {
    let members = world.prefab_instance_members(root).into_iter();
    let members = members.map(|member| member.to_string());
    std::iter::once(uuid_text(world, root))
        .chain(members)
        .collect()
}

fn read_new_uuid(text: &str) -> Result<Uuid> {
    if text.is_empty() {
        return Ok(Uuid::new_random());
    }
    match Uuid::parse(text) {
        Some(uuid) => Ok(uuid),
        None => bail!("invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)"),
    }
}

fn read_prefab_path(path: &str) -> Result<PrefabPath> {
    check_form::<Prefab>(path)?;
    Ok(PrefabPath::from_text(path))
}

#[derive(Clone, Debug, Reflect)]
struct LocalToWorld {
    /// The anchor, by uuid or by a name only it has
    #[field(required)]
    uuid: String,
    /// The points in the anchor's own space, meters
    #[field(required)]
    points: Vec<LocalPoint>,
}

#[derive(Clone, Debug, Reflect)]
struct LocalPoint {
    #[field(required)]
    position: WorldPosition,
    rotation: Option<Quat>,
}

fn local_to_world(commands: &EditorCommands, params: LocalToWorld) -> Result<Json> {
    let world = &commands.runtime().world;
    let anchor = find_target(world, &params.uuid)?;
    if params.points.is_empty() {
        bail!("points needs at least one point");
    }
    let Some(place) = world.get::<GlobalTransform>(anchor) else {
        bail!("the anchor has no Transform, so there is no pose to place by");
    };
    let points = params.points.iter().map(|point| {
        let offset = point.position.offset_from(WorldPosition::default());
        let position = place.position + place.rotation.as_dquat() * offset;
        let rotation = place.rotation * point.rotation.unwrap_or_default();
        json_object! {
            "position": position.to_json(FieldFilter::All),
            "rotation": rotation.normalize().to_json(FieldFilter::All),
        }
    });
    Ok(json_object! {
        "anchor": json_object! {
            "uuid": uuid_text(world, anchor), "name": world.name_of(anchor),
        },
        "points": points.collect::<Vec<_>>(),
    })
}

#[derive(Clone, Debug, Reflect)]
struct Spawn {
    /// The new entity's name
    name: String,
    /// Empty picks a new random uuid
    uuid: String,
    /// Built-in shape to draw and collide with, 1 m wide: adds Transform, Mesh and a fitting Collider (none on an
    /// entity with a parent); Components changes their fields
    primitive: Option<String>,
    /// The fields to set by component name; {} adds a component with its defaults
    components: Json,
    /// World position to face, in place of Transform.rotation
    look_at: Option<WorldPosition>,
}

fn add_placement_problems(editor: &WorldEditor, entity: EntityId, answer: &mut Json) {
    let problems = editor.describe_placement_problems(entity);
    if !problems.is_empty() {
        answer.set("placement_problems", problems);
    }
}

fn spawn(editor: &mut WorldEditor, params: Spawn) -> Result<Json> {
    let uuid = read_new_uuid(&params.uuid)?;
    let primitive = params.primitive.filter(|path| !path.is_empty());
    if let Some(path) = &primitive
        && !BUILTIN_MESH_PATHS.contains(&&**path)
    {
        bail!(
            "Primitive: '{path}' is not one of {}",
            BUILTIN_MESH_PATHS.join(", ")
        );
    }
    let components = resolve_links(editor.world(), params.components)?;
    let created = editor.spawn(
        uuid,
        &params.name,
        primitive.as_deref(),
        &components,
        params.look_at,
    )?;
    let world = editor.world();
    let count = world.entities().count();
    info!(
        "Spawned entity '{}' (uuid={uuid}, alive={count})",
        params.name
    );
    let mut answer = describe_entity(world, created);
    add_placement_problems(editor, created, &mut answer);
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct Patch {
    /// The entity, by uuid or by a name only it has
    #[field(required)]
    uuid: String,
    /// The entity's new name
    name: Option<String>,
    /// Fields to change by component name; a component the entity does not have is added ({} adds it with its
    /// defaults)
    components: Json,
    /// Names of the components to take off the entity
    remove_components: Vec<String>,
    /// World position to face, in place of Transform.rotation
    look_at: Option<WorldPosition>,
    /// When ChildOf is set or removed, writes the Transform that leaves the entity where it is
    keep_world_transform: bool,
}

fn patch(editor: &mut WorldEditor, params: Patch) -> Result<Json> {
    let entity = find_target(editor.world(), &params.uuid)?;
    let changes = EntityChanges {
        name: params.name,
        components: resolve_links(editor.world(), params.components)?,
        remove_components: params.remove_components,
        look_at: params.look_at,
        place: if params.keep_world_transform {
            PlaceUnderNewParent::KeepWorld
        } else {
            PlaceUnderNewParent::KeepLocal
        },
    };
    editor.change(entity, &changes)?;
    let world = editor.world();
    let mut answer = describe_entity(world, entity);
    if let Some(instance) = find_instance_of(world, entity) {
        let shared = json_object! {
            "root_uuid": uuid_text(world, instance.root),
            "prefab": instance.prefab.as_str(),
            "live_instances": instance.live_instance_count,
        };
        answer.set("prefab_instance", shared);
    }
    if changes.moves_entity() {
        add_placement_problems(editor, entity, &mut answer);
    }
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct Duplicate {
    /// The entity, by uuid or by a name only it has
    #[field(required)]
    uuid: String,
    /// More entities to copy together with it, by uuid or name; their copies come back in root_uuids
    with_uuids: Vec<String>,
}

fn describe_copies(world: &World, copies: &EntityCopies) -> Json {
    let first = copies.roots.first();
    let mut answer = first.map_or_else(Json::object, |&root| describe_entity(world, root));
    answer.set("entity_uuids", uuids(world, &copies.all));
    answer.set("root_uuids", uuids(world, &copies.roots));
    answer
}

fn duplicate(editor: &mut WorldEditor, params: Duplicate) -> Result<Json> {
    let asked = std::iter::once(&params.uuid).chain(&params.with_uuids);
    let roots = asked.map(|asked| find_target(editor.world(), asked));
    let copies = editor.duplicate(&roots.collect::<Result<Vec<_>>>()?)?;
    Ok(describe_copies(editor.world(), &copies))
}

#[derive(Clone, Debug, Reflect)]
struct Paste {
    /// {"entities": [{"Uuid", "Name", "Root", "components"}]}, the text that Copy (Ctrl+C) in the Editor puts on the
    /// clipboard
    #[field(required)]
    copied: Json,
}

fn paste(editor: &mut WorldEditor, params: Paste) -> Result<Json> {
    let copies = editor.paste(&params.copied)?;
    Ok(describe_copies(editor.world(), &copies))
}

#[derive(Clone, Debug, Reflect)]
pub(super) struct Target {
    /// The entity, by uuid or by a name only it has
    #[field(required)]
    pub uuid: String,
}

fn despawn(editor: &mut WorldEditor, params: Target) -> Result<Json> {
    let entity = find_target(editor.world(), &params.uuid)?;
    let uuid = uuid_text(editor.world(), entity);
    let removed = editor.despawn(entity)?;
    let world = editor.world();
    let broken = find_links_to(world, &removed).into_iter().map(|link| {
        json_object! {
            "uuid": uuid_text(world, link.entity),
            "name": world.name_of(link.entity),
            "field": link.field,
        }
    });
    let broken: Vec<_> = broken.collect();
    let removed: Vec<_> = removed.iter().map(Uuid::to_string).collect();
    let mut answer = json_object! { "uuid": uuid, "despawned_uuids": removed };
    if !broken.is_empty() {
        answer.set("broken_links", broken);
    }
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct SpawnPrefab {
    /// A prefab path such as game://prefabs/projectile_ball.prefab.json
    #[field(required)]
    path: String,
    /// The root's name; empty keeps the prefab's
    name: String,
    /// The root's uuid; empty picks a new random one
    uuid: String,
    /// The parent entity, by name or uuid
    parent: String,
    /// World position, or one relative to Parent; left out: the origin
    position: Option<WorldPosition>,
    /// World position the root faces; not with Parent
    look_at: Option<WorldPosition>,
}

fn spawn_prefab(editor: &mut WorldEditor, params: SpawnPrefab) -> Result<Json> {
    let mut options = SpawnOptions::at(params.position.unwrap_or_default()).with_name(params.name);
    if !params.parent.is_empty() {
        let world = editor.world();
        let parent = read_link(world, &Json::from(params.parent.as_str()));
        let parent = parent.map_err(|error| error.context("parent"))?;
        options.parent = parent.map(EntityRef::to);
    }
    let uuid = read_new_uuid(&params.uuid)?;
    let spawn = PendingSpawn {
        prefab: PrefabPath::from_text(params.path.as_str()),
        root: uuid,
        options,
    };
    let root = editor.spawn_prefab(spawn, params.look_at)?;
    let world = editor.world();
    let entity_uuids = instance_uuids(world, root);
    info!(
        "Spawned prefab '{}' (root uuid={uuid}, {} entities)",
        params.path,
        entity_uuids.len()
    );
    let mut answer = describe_entity(world, root);
    answer.set("prefab", params.path);
    answer.set("entity_uuids", entity_uuids);
    add_placement_problems(editor, root, &mut answer);
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct CreatePrefab {
    /// The entity to save as a prefab, with its children, by uuid or name
    #[field(required)]
    uuid: String,
    /// The new prefab file
    #[field(required)]
    path: String,
}

fn create_prefab(editor: &mut WorldEditor, params: CreatePrefab) -> Result<Json> {
    let root = find_target(editor.world(), &params.uuid)?;
    let instance = editor.save_as_prefab(root, &read_prefab_path(&params.path)?)?;
    let world = editor.world();
    let entity_uuids = instance_uuids(world, instance);
    info!(
        "Saved {} entities as prefab '{}'",
        entity_uuids.len(),
        params.path
    );
    Ok(json_object! {
        "prefab": params.path,
        "uuid": uuid_text(world, instance),
        "entity_uuids": entity_uuids,
    })
}

#[derive(Clone, Debug, Reflect)]
struct UnpackPrefab {
    /// The top entity of the instance, by uuid or by a name only it has
    #[field(required)]
    uuid: String,
}

fn unpack_prefab(editor: &mut WorldEditor, params: UnpackPrefab) -> Result<Json> {
    let root = find_target(editor.world(), &params.uuid)?;
    editor.unpack_prefab(root)?;
    Ok(json_object! { "uuid": uuid_text(editor.world(), root), "unpacked": true })
}

#[derive(Clone, Debug, Reflect)]
struct CreateVariant {
    /// The prefab to take everything from
    #[field(required)]
    base: String,
    /// The new prefab file
    #[field(required)]
    path: String,
}

fn create_variant(editor: &mut WorldEditor, params: CreateVariant) -> Result<Json> {
    let base = read_prefab_path(&params.base)?;
    let path = read_prefab_path(&params.path)?;
    editor.create_prefab_variant(&base, &path)?;
    info!(
        "Created prefab '{}', a variant of '{}'",
        params.path, params.base
    );
    Ok(json_object! { "prefab": params.path, "base_prefab": params.base })
}
