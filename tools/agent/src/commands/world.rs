use std::collections::HashSet;

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::describe_unknown_name;
use plana_core::reflect::{FieldFilter, NamedEnum, Reflect, TypeInfo};
use plana_runtime::runtime::Runtime;
use plana_world::components::Tag;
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
            "The one way to read the World: alive entities and their component values (filters, Limit/Offset; Limit 0 \
             lists none), IncludeResources for every World resource (tunings by tuning_patch domain, game resources by \
             type name), Schemas [\"PointLight\"] for the fields of component, request and message types. Pass \
             ShowComponents when you need only some: every component of every entity is a very long answer. A field \
             that links to an entity shows {Uuid, Name}, {Uuid, Missing: true} when that entity is gone, or null; \
             every tool that sets one takes the entity's name, its uuid when several share the name, or null. Engine \
             internals outside the World are engine_state, one entity's engine internals entity_inspect, timings \
             perf_inspect. World \"ui\" reads the UI world instead: the open screens' entities, NodeRuntime their \
             boxes in display pixels, InteractionRuntime their button states (screens and focus: engine_state ui)",
            query,
        ),
        EditorCommand::query(
            "engine_state",
            "Engine internals that are not World data, by part: 'runtime' (default) is the run itself (paused, \
             GamePaused, play speed, rewind, frame counts), 'all' every part (very long); what the renderer drew last \
             ('render'), the graphics card ('rhi'), assets, physics and animation caches, the schedule \
             ('systems'), the input resolved last frame, the audio device and clock ('audio'), the World's storage counts ('world'). 'game' is the running game module, its scene match and the \
             game state it is in; 'ui' the open UI screens (bottom first, input mode, cancel action) and the focused \
             button; 'hot_reload' the changed files that failed to load or cook and why, and what cooks now. Entities, \
             components and resources (tunings, game values, SequencePlayer and SequencePlayerRuntime) are \
             world_query; one entity's engine internals entity_inspect; timings perf_inspect",
            state,
        )
        .with_parameter_schema(
            "Part",
            json_object! { "type": "string", "enum": known_parts() },
        ),
        EditorCommand::query(
            "entity_inspect",
            "One entity's engine internals: physics (body, character, ragdoll) and anim (graph, blend space, IK, \
             retarget, morphs; motion matching: the situation, what decided it, the closest clips and their costs). \
             All its motion matching clips are motion_inspect, its component values world_query {Uuid}",
            inspect_entity,
        ),
        EditorCommand::query(
            "motion_inspect",
            "The motion matching clips of a character and how each moves it, to choose the Situations of a clip in the \
             graph file: length, turn from start to end (+ is left), speed and way at the start and the end (WayDeg \
             from where it faces: 0 ahead, + left, 180 back, null standing). Mirrors, which play in the same \
             situations and turn the other way, are not listed. Why a clip plays right now is entity_inspect",
            inspect_motion,
        ),
        EditorCommand::control(
            "world_send_request",
            "Send a one-shot command to an engine system, the same request game code sends (start a roll: Type \
             AnimationActionRequest, Fields {Target: \"Hero\", StateName: \"Rolling\"}). The next tick's consumer \
             takes it; nothing is saved to the scene. world_query Schemas [<type>] describes a request's fields",
            send_request,
        )
        .with_parameter_schema("Type", names_of(world.request_types())),
        EditorCommand::query(
            "world_read_messages",
            "Read what happened in the last tick: the messages of one type that engine and game systems wrote (Type \
             CollisionMessage: contacts and trigger overlaps; AnimationNotifyMessage: footsteps). Step with sim_step, \
             then read; each tick starts empty. world_query Schemas [<type>] describes a message's fields",
            read_messages,
        )
        .with_parameter_schema("Type", names_of(world.message_types())),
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
    /// Show only these components of the matched entities; [] shows only uuid, name and tag
    #[field(default = vec!["all".to_owned()])]
    show_components: Vec<String>,
    /// Names of the component, request or message types whose fields to describe
    schemas: Vec<String>,
    /// true adds every tuning domain and game resource
    include_resources: bool,
    /// Most entities to list; 0 lists none
    #[field(default = 10_000)]
    limit: u32,
    /// Skip this many matched entities first
    offset: u32,
}

fn find_pools<'w>(world: &'w World, names: &[String]) -> Result<Vec<&'w dyn AnyPool>> {
    let find = |name: &String| {
        let unknown = || {
            Error::new(
                ErrorCode::NotFound,
                format!("unknown component type '{name}'"),
            )
        };
        world.pool_by_name(name).ok_or_else(unknown)
    };
    names.iter().map(find).collect()
}

fn tag_of(world: &World, entity: EntityId) -> &str {
    world.get::<Tag>(entity).map_or("", |tag| &tag.tag)
}

fn describe_schemas(world: &World, names: &[String]) -> Result<Json> {
    let types = [
        world.component_types(),
        world.request_types(),
        world.message_types(),
    ]
    .concat();
    let mut schemas = Json::object();
    for name in names {
        let Some(info) = types.iter().find(|info| info.name == name) else {
            return Err(Error::new(
                ErrorCode::NotFound,
                format!("Schemas: no component, request or message type '{name}'"),
            ));
        };
        schemas.set(name.as_str(), info.json_schema());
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
    resources
}

fn query(commands: &EditorCommands, params: Query) -> Result<Json> {
    let runtime = commands.runtime();
    let world = match params.world {
        QueriedWorld::Game => &runtime.world,
        QueriedWorld::Ui => runtime.ui().world(),
    };
    let required = find_pools(world, &params.with_components).context("WithComponents")?;
    let excluded = find_pools(world, &params.without_components).context("WithoutComponents")?;
    let shows_all = params.show_components == ["all"];
    if !shows_all {
        find_pools(world, &params.show_components).context("ShowComponents")?;
    }
    let schemas = describe_schemas(world, &params.schemas)?;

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
    let alive = world.entities().all();
    let alive_count = alive.len();
    let matched: Vec<_> = alive.into_iter().filter(matches).collect();
    let shown: HashSet<_> = params.show_components.iter().collect();
    let describe = |&entity: &EntityId| {
        if shown.is_empty() {
            return json_object! {
                "Uuid": world.entities().expect_uuid(entity).to_string(),
                "Name": world.name_of(entity),
                "Tag": tag_of(world, entity),
            };
        }
        let mut described = describe_entity(world, entity);
        if !shows_all {
            let mut kept = Json::object();
            for (name, component) in described["Components"].members() {
                if shown.contains(name) {
                    kept.set(name.as_str(), component.clone());
                }
            }
            described.set("Components", kept);
        }
        described
    };
    let page = matched
        .iter()
        .skip(params.offset as usize)
        .take(params.limit as usize);
    let mut answer = json_object! {
        "SceneName": &*world.scene_name,
        "TotalAlive": alive_count,
        "MatchedCount": matched.len(),
        "Entities": page.map(describe).collect::<Vec<_>>(),
    };
    if params.include_resources {
        answer.set("Resources", describe_resources(world));
    }
    if !params.schemas.is_empty() {
        answer.set("Schemas", schemas);
    }
    Ok(answer)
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
        "Uuid": world.entities().expect_uuid(entity).to_string(),
        "Name": world.name_of(entity),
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
    Ok(json_object! { "Count": clips.elements().len(), "Clips": clips })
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
    Ok(json_object! { "Sent": true, "Type": name })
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
    Ok(json_object! { "Type": name, "Messages": messages })
}
