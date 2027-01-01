use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::describe_unknown_name;
use plana_core::reflect::{FieldFilter, NamedEnum, Reflect, TypeInfo};
use plana_core::string_id::StringId;
use plana_gameplay::ui::UiActionNames;
use plana_runtime::runtime::Runtime;
use plana_world::components::{Name, Tag};
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::world::World;

use super::entity::Target;
use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::entity_links::{describe_entity, find_target, resolve_links_of, show_links_of};

pub fn commands(world: &World) -> Vec<EditorCommand> {
    let names_of = |types: Vec<&'static TypeInfo>| {
        let names: Vec<_> = types.iter().map(|info| info.name).collect();
        json_object! { "type": "string", "enum": names }
    };
    vec![
        EditorCommand::query(
            "world_query",
            "The one way to read the World: alive entities and their component values (filters, limit/offset; limit 0 \
             lists none), include_resources for every World resource (tunings by tuning_patch domain, game resources by \
             type name) and every ViewModel, which is what screens show, schemas [\"PointLight\", \"bag.drop\"] for \
             the fields of component, request, message and ViewModel types and for the place of a UI action in the \
             game's code. schemas alone returns no entities. Add a filter, show_components or limit to also list them. A field \
             that links to an entity shows {uuid, name}, {uuid, missing: true} when that entity is gone, or null; \
             every tool that sets one takes the entity's name, its uuid when several share the name, or null. Engine \
             internals outside the World are engine_state, one entity's engine internals entity_inspect, timings \
             perf_inspect. World \"ui\" reads the UI world instead: the open screens' entities, NodeRuntime their \
             boxes in display pixels, InteractionRuntime their button states (screens and focus: engine_state ui)",
            query,
        ),
        EditorCommand::query(
            "engine_state",
            "Engine internals that are not World data, by part: 'runtime' (default) is the run itself (paused, \
             game_paused, play speed, rewind, frame counts), 'all' every part (very long); what the renderer drew last \
             ('render'), the graphics card ('rhi'), assets, physics and animation caches, the schedule \
             ('systems'), the input resolved last frame, the audio device and clock ('audio'), the World's storage counts ('world'). 'game' is the running game module, its scene match and the \
             game state it is in; 'ui' the open UI screens (bottom first, input mode, cancel action) and the focused \
             button; 'hot_reload' the changed files that failed to load or cook and why, and what cooks now. Entities, \
             components and resources (tunings, game values, SequencePlayer and SequencePlayerRuntime) are \
             world_query; one entity's engine internals entity_inspect; timings perf_inspect",
            state,
        )
        .with_parameter_schema(
            "part",
            json_object! { "type": "string", "enum": known_parts() },
        ),
        EditorCommand::query(
            "entity_inspect",
            "One entity's engine internals: physics (body, character, ragdoll) and anim (graph, blend space, IK, \
             retarget, morphs; motion matching: the situation, what decided it, the closest clips and their costs). \
             All its motion matching clips are motion_inspect, its component values world_query {uuid}",
            inspect_entity,
        ),
        EditorCommand::query(
            "motion_inspect",
            "The motion matching clips of a character and how each moves it, to choose the situations of a clip in the \
             graph file: length, turn from start to end (+ is left), speed and way at the start and the end (way_deg \
             from where it faces: 0 ahead, + left, 180 back, null standing). Mirrors, which play in the same \
             situations and turn the other way, are not listed. Why a clip plays right now is entity_inspect",
            inspect_motion,
        ),
        EditorCommand::control(
            "world_send_request",
            "Send a one-shot command to an engine system, the same request game code sends (start a roll: type \
             AnimationMontageRequest, fields {target: \"Hero\", montage: \"Rolling\"}). The next tick's consumer \
             takes it; nothing is saved to the scene. world_query schemas [<type>] describes a request's fields",
            send_request,
        )
        .with_parameter_schema("type", names_of(world.request_types())),
        EditorCommand::query(
            "world_read_messages",
            "Read what happened in the last tick: the messages of one type that engine and game systems wrote (type \
             CollisionMessage: contacts and trigger overlaps; AnimationNotifyMessage: footsteps). Step with sim_step, \
             then read; each tick starts empty. world_query schemas [<type>] describes a message's fields",
            read_messages,
        )
        .with_parameter_schema("type", names_of(world.message_types())),
    ]
}

fn known_parts() -> Vec<&'static str> {
    ["all", "agent"]
        .into_iter()
        .chain(Runtime::part_names())
        .collect()
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
#[named_enum(snake_case)]
enum QueriedWorld {
    #[default]
    Game,
    Ui,
}

#[derive(Clone, Debug, Reflect)]
struct Query {
    /// ui: the entities of the open UI screens
    world: QueriedWorld,
    /// Only entities that have all of these
    with_components: Vec<String>,
    /// Only entities that have none of these
    without_components: Vec<String>,
    /// Only entities with exactly this name
    name: String,
    /// Only entities whose name holds this text, upper and lower case as written
    name_contains: String,
    /// Only entities whose Tag component is this
    tag: String,
    /// Only the entity with this uuid
    uuid: String,
    /// Show only these components. An empty list shows uuid, name and tag. The default shows all components.
    show_components: Option<Vec<String>>,
    /// Names to describe: component, request, message and ViewModel types, and UI actions ("bag.drop"), which tell
    /// what they take from their control and which variant of which enum in the code they are
    schemas: Vec<String>,
    /// true adds every tuning domain, game resource and ViewModel
    include_resources: bool,
    /// Most entities to list. Default 10000, or 0 for a schema request without entity options
    limit: Option<u32>,
    /// Skip this many matched entities first
    offset: u32,
}

fn find_pools<'w>(world: &'w World, names: &[String]) -> Result<Vec<&'w dyn AnyPool>> {
    let find = |name: &String| {
        let unknown = || Error::not_found(format!("unknown component type '{name}'"));
        world.pool_by_name(name).ok_or_else(unknown)
    };
    names.iter().map(find).collect()
}

fn tag_of(world: &World, entity: EntityId) -> &str {
    world.get::<Tag>(entity).map_or("", |tag| &tag.tag)
}

fn describe_schemas(world: &World, names: &[String]) -> Result<Json> {
    if names.is_empty() {
        return Ok(Json::object());
    }
    let types = [
        world.component_types(),
        world.request_types(),
        world.message_types(),
        world.view_model_types(),
    ]
    .concat();
    let actions = world.resource::<UiActionNames>();
    let find_action = |name: &str| actions.and_then(|actions| actions.find(StringId::new(name)));
    let mut schemas = Json::object();
    for name in names {
        let schema = if let Some(info) = types.iter().find(|info| info.name == name) {
            info.json_schema()
        } else if let Some(action) = find_action(name) {
            let takes = action.takes.unwrap_or_default().iter();
            let takes: Vec<_> = takes.map(|part| format!("{part:?}")).collect();
            json_object! { "ui_action": name.as_str(), "takes": takes, "code": action.code }
        } else {
            return Err(Error::not_found(format!(
                "Schemas: no component, request, message or ViewModel type and no UI action '{name}'"
            )));
        };
        schemas.set(name.as_str(), schema);
    }
    Ok(schemas)
}

fn describe_resources(world: &World) -> Json {
    let mut resources = Json::object();
    for slot in world.tunings() {
        let values = world.tuning_to_json(slot.name, FieldFilter::Saved);
        resources.set(slot.name, values);
    }
    for (name, fields) in world.game_resources_to_json(FieldFilter::All).members() {
        let mut fields = fields.clone();
        if let Some(info) = world.game_resource_type(name) {
            show_links_of(world, info, &mut fields);
        }
        resources.set(name.as_str(), fields);
    }
    for (name, fields) in world.view_models_to_json().members() {
        resources.set(name.as_str(), fields.clone());
    }
    resources
}

fn query(commands: &EditorCommands, params: Query) -> Result<Json> {
    let runtime = commands.runtime();
    let world = match params.world {
        QueriedWorld::Game => &runtime.world,
        QueriedWorld::Ui => runtime.ui().world(),
    };
    let required = find_pools(world, &params.with_components).context("with_components")?;
    let excluded = find_pools(world, &params.without_components).context("without_components")?;
    let shown = params
        .show_components
        .as_deref()
        .filter(|names| *names != ["all"])
        .map(|names| find_pools(world, names))
        .transpose()
        .context("show_components")?;
    let schemas = describe_schemas(world, &params.schemas)?;

    let filtered = !required.is_empty()
        || !excluded.is_empty()
        || !params.uuid.is_empty()
        || !params.name.is_empty()
        || !params.name_contains.is_empty()
        || !params.tag.is_empty();
    let lists_entities = params.schemas.is_empty()
        || filtered
        || params.show_components.is_some()
        || params.offset != 0;
    let limit = params
        .limit
        .unwrap_or(if lists_entities { 10_000 } else { 0 });
    let matches = |&entity: &EntityId| {
        let name = world.name_of(entity);
        let uuid = world.entities().expect_uuid(entity);
        (params.uuid.is_empty() || uuid.to_string() == params.uuid)
            && (params.name.is_empty() || name == params.name)
            && name.contains(&params.name_contains)
            && (params.tag.is_empty() || tag_of(world, entity) == params.tag)
            && required.iter().all(|pool| pool.contains(entity))
            && !excluded.iter().any(|pool| pool.contains(entity))
    };
    let alive_count = world.entities().count();
    let (matched_count, entities) = if !filtered && limit == 0 {
        (alive_count, Vec::new())
    } else {
        let mut matched = world.entities().all();
        if filtered {
            matched.retain(matches);
        }
        let count = matched.len();
        let page = matched
            .into_iter()
            .skip(params.offset as usize)
            .take(limit as usize);
        let entities = page
            .map(|entity| match &shown {
                None => describe_entity(world, entity),
                Some(pools) => describe_selected(world, entity, pools),
            })
            .collect();
        (count, entities)
    };
    let mut answer = json_object! {
        "scene_name": &*world.scene_name,
        "total_alive": alive_count,
        "matched_count": matched_count,
        "entities": entities,
    };
    if params.include_resources {
        answer.set("resources", describe_resources(world));
    }
    if !params.schemas.is_empty() {
        answer.set("schemas", schemas);
    }
    Ok(answer)
}

fn describe_selected(world: &World, entity: EntityId, pools: &[&dyn AnyPool]) -> Json {
    let mut answer = json_object! {
        "uuid": world.entities().expect_uuid(entity).to_string(),
        "name": world.name_of(entity),
    };
    if pools.is_empty() {
        answer.set("tag", tag_of(world, entity));
        return answer;
    }
    let mut components = Json::object();
    for pool in pools {
        let info = pool.info();
        if info.name != Name::NAME
            && let Some(mut fields) = pool.read_json(entity, FieldFilter::All)
        {
            show_links_of(world, info, &mut fields);
            components.set(info.name, fields);
        }
    }
    answer.set("components", components);
    answer
}

#[derive(Clone, Debug, Reflect)]
struct State {
    /// The part to read
    #[field(default = "runtime".to_owned())]
    part: String,
}

fn state(commands: &EditorCommands, params: State) -> Result<Json> {
    let runtime = commands.runtime();
    match params.part.as_str() {
        "agent" => Ok(commands.inspect()),
        "all" => {
            let mut all = json_object! { "agent": commands.inspect() };
            for name in Runtime::part_names() {
                all.set(name, runtime.inspect_part(name).unwrap_or_default());
            }
            Ok(all)
        }
        part => runtime
            .inspect_part(part)
            .ok_or_else(|| Error::invalid(describe_unknown_name("part", part, &known_parts()))),
    }
}

fn inspect_entity(commands: &EditorCommands, params: Target) -> Result<Json> {
    let runtime = commands.runtime();
    let world = &runtime.world;
    let entity = find_target(world, &params.uuid)?;
    let mut answer = json_object! {
        "uuid": world.entities().expect_uuid(entity).to_string(),
        "name": world.name_of(entity),
    };
    for (part, inner) in runtime.inspect_entity(entity).members() {
        answer.set(part.as_str(), inner.clone());
    }
    Ok(answer)
}

#[derive(Clone, Debug, Reflect)]
struct InspectMotion {
    /// Character's uuid or unique name
    #[field(required)]
    uuid: String,
    /// Only the clips for it: Stand, Start, Go, Turn, TurnBack or Stop. Empty: all
    situation: String,
}

fn inspect_motion(commands: &EditorCommands, params: InspectMotion) -> Result<Json> {
    let runtime = commands.runtime();
    let entity = find_target(&runtime.world, &params.uuid)?;
    let clips = runtime.inspect_motion_clips(entity, &params.situation)?;
    Ok(json_object! { "count": clips.elements().len(), "clips": clips })
}

fn find_type(
    types: &[&'static TypeInfo],
    kind: &str,
    name: &str,
    code: ErrorCode,
) -> Result<&'static TypeInfo> {
    types
        .iter()
        .find(|info| info.name == name)
        .copied()
        .ok_or_else(|| {
            let known: Vec<_> = types.iter().map(|info| info.name).collect();
            let message = format!(
                "unknown {kind} type '{name}' ({kind} types: {})",
                known.join(", ")
            );
            Error::new(code, message)
        })
}

#[derive(Clone, Debug, Reflect)]
struct SendRequest {
    /// The request type to send
    #[field(required)]
    r#type: String,
    /// The request's fields
    fields: Json,
}

fn send_request(commands: &mut EditorCommands, params: SendRequest) -> Result<Json> {
    let world = &commands.runtime().world;
    let name = params.r#type;
    let info = find_type(
        &world.request_types(),
        "request",
        &name,
        ErrorCode::InvalidData,
    )?;
    let fields = resolve_links_of(world, info, params.fields)?;
    commands
        .runtime_mut()
        .send_recorded_request(&name, &fields)?;
    Ok(json_object! { "sent": true, "type": name })
}

#[derive(Clone, Debug, Reflect)]
struct ReadMessages {
    /// The message type to read
    #[field(required)]
    r#type: String,
}

fn read_messages(commands: &EditorCommands, params: ReadMessages) -> Result<Json> {
    let world = &commands.runtime().world;
    let name = params.r#type;
    let info = find_type(
        &world.message_types(),
        "message",
        &name,
        ErrorCode::NotFound,
    )?;
    let Json::Array(mut messages) = world.messages_to_json(&name)? else {
        bail!("the messages of '{name}' are no list");
    };
    for fields in &mut messages {
        show_links_of(world, info, fields);
    }
    Ok(json_object! { "type": name, "messages": messages })
}
