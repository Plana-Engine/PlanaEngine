//! The commands as tools of the Model Context Protocol.

use std::borrow::Cow;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::build_info::BuildInfo;
use rmcp::ServerHandler;
use rmcp::model::{
    CallToolRequestParams, CallToolResponse, CallToolResult, ContentBlock, CustomRequest,
    CustomResult, ErrorCode as RpcCode, ErrorData, Implementation, ListToolsResult,
    PaginatedRequestParams, ServerCapabilities, ServerConfig, Tool, ToolAnnotations,
};
use rmcp::service::{RequestContext, RoleServer, serve_directly_with_ct};
use serde_json::Value;
use tokio_util::sync::CancellationToken;

use crate::command::CommandKind;
use crate::commands::log::new_problems;
use crate::json_rpc::invoke_method;
use crate::network::Network;
use crate::{EditSource, EditorCommands, EngineHandle};

const INSTRUCTIONS: &str = "PlanaEngine axis convention: right-handed, +Y up, units in meters. Every entity, cameras included, faces its \
    local -Z axis; its right is local +X and its up is local +Y. To place something in front of, beside or above an \
    entity, entity_local_to_world turns the offset into world values. Rotations are degrees [pitch, yaw, roll] about \
    x, y, z (right-hand rule, applied yaw, then pitch, then roll): yaw +90 turns -Z toward -X (a left turn), pitch \
    +30 tilts -Z up. look_at turns local -Z toward the target. Positions are [x, y, z] in meters. A \
    SpotLight shines along its entity's local -Z (aim it with look_at); a PointLight lights every direction within \
    range_m, and a RectLight is a glowing rectangle of size_m that shines along local -Z, or both ways with two_sided. \
    When a light comes out of a glowing mesh (bulb, sign), set its source_mesh to that entity: the mesh then glows by \
    the light's lumens and does not block it. Light units are physical (lux / lumens / nits): \
    DirectionalLight.illuminance_lux (direct sun ~ 100000, moonlight ~ 0.3), PointLight / SpotLight / \
    RectLight.intensity_lm (60 W bulb ~ 800, stage moving head ~ 30000; a spot's cone never changes its brightness), \
    Environment.sky_luminance_nits. Overall image brightness is the active camera's Exposure.ev100 (sunny day ~ 14.5, \
    indoor ~ 8, night stage ~ 5; higher = darker): keep lights at real-world values and change the exposure, not the \
    lights, to brighten or darken a shot. The active camera is the Camera with is_active and the highest order; its \
    lens is in Projection, Exposure and DepthOfField. Each tool description ends with its kind: [query] only reads; \
    [edit] changes the world and scene_save keeps exactly the changed fields; [control] drives the engine (stepping, \
    timeline, tuning, files, undo). Save only when the user asks. To make or polish a prefab, open it by itself with \
    scene_load, look at it with render_turnaround before and after each change, and keep the file's part names. \
    scene_reload restarts the loaded scene from its file; engine_quit closes the engine. replay_save keeps the input \
    since the scene started (use it when the user says something just looked wrong) and replay_play shows it again.";

/// The tools for the clients of one server.
#[derive(Clone)]
pub(crate) struct AgentService {
    engine: EngineHandle,
    source: EditSource,
    /// The last log line whose problems a client was told.
    log_seen: Arc<AtomicU64>,
    stopping: CancellationToken,
}

impl AgentService {
    pub fn new(commands: &EditorCommands, session: &str, stopping: CancellationToken) -> Self {
        Self {
            engine: commands.handle(),
            source: EditSource::agent(session),
            log_seen: Arc::new(AtomicU64::new(commands.history().last_sequence())),
            stopping,
        }
    }

    async fn on_engine<T: Send + 'static>(
        &self,
        work: impl FnOnce(&mut EditorCommands) -> T + Send + 'static,
    ) -> std::result::Result<T, ErrorData> {
        let answer = tokio::select! {
            // An answer that is there goes out before the server stops.
            biased;
            answer = self.engine.run(work) => answer,
            () = self.stopping.cancelled() => None,
        };
        answer.ok_or_else(|| ErrorData::internal_error("the engine is stopping", None))
    }
}

impl ServerHandler for AgentService {
    fn get_info(&self) -> ServerConfig {
        ServerConfig::new(ServerCapabilities::builder().enable_tools().build())
            .with_server_info(Implementation::new(
                "plana-engine",
                BuildInfo::read().commit,
            ))
            .with_instructions(INSTRUCTIONS)
    }

    async fn list_tools(
        &self,
        _: Option<PaginatedRequestParams>,
        _: RequestContext<RoleServer>,
    ) -> std::result::Result<ListToolsResult, ErrorData> {
        let tools = self.on_engine(list_tools).await?;
        Ok(ListToolsResult::with_all_items(tools))
    }

    async fn call_tool(
        &self,
        request: CallToolRequestParams,
        _: RequestContext<RoleServer>,
    ) -> std::result::Result<CallToolResponse, ErrorData> {
        let params = from_serde(Value::Object(request.arguments.unwrap_or_default()));
        let Self {
            source, log_seen, ..
        } = self.clone();
        self.on_engine(move |commands| {
            let result = commands.invoke(&request.name, &params, &source);
            tool_result(commands, result, &log_seen).into()
        })
        .await
    }

    /// A command by its name as the method, for scripts that speak plain JSON-RPC.
    async fn on_custom_request(
        &self,
        request: CustomRequest,
        _: RequestContext<RoleServer>,
    ) -> std::result::Result<CustomResult, ErrorData> {
        let source = self.source.clone();
        let params = request.params.map_or_else(Json::object, from_serde);
        let result = self
            .on_engine(move |commands| invoke_method(commands, &request.method, &params, &source))
            .await?;
        result
            .map(|answer| CustomResult::new(to_serde(answer)))
            .map_err(|error| ErrorData::new(RpcCode(error.code), error.message, None))
    }
}

/// The answer to `tools/list` for those who do not speak MCP.
pub(crate) fn describe_tools(commands: &mut EditorCommands) -> Json {
    let tools = ListToolsResult::with_all_items(list_tools(commands));
    from_serde(serde_json::to_value(tools).expect("the tools are plain JSON"))
}

fn list_tools(commands: &mut EditorCommands) -> Vec<Tool> {
    let told = commands.list();
    let told = told.iter().filter(|command| !command.for_editor_only);
    told.map(|command| {
        let only_reads = command.kind == CommandKind::Query;
        let Value::Object(schema) = to_serde(command.input_schema.clone()) else {
            unreachable!("the schema of a command's parameters is an object");
        };
        let description = Cow::Owned(command.description.clone());
        Tool::new_with_raw(command.name, Some(description), schema).with_annotations(
            ToolAnnotations::new()
                .read_only(only_reads)
                .destructive(!only_reads),
        )
    })
    .collect()
}

/// What a client reads while no engine runs.
pub(crate) fn describe_server(commands: &mut EditorCommands) -> Json {
    let tools = serde_json::to_value(list_tools(commands)).expect("the tools are plain JSON");
    json_object! { "instructions": INSTRUCTIONS, "tools": from_serde(tools) }
}

fn tool_result(
    commands: &EditorCommands,
    result: Result<Json>,
    log_seen: &AtomicU64,
) -> CallToolResult {
    let failed = result.is_err();
    let mut answer = result.unwrap_or_else(|error| json_object! { "error": error.message });
    add_new_problems(commands, &mut answer, log_seen);
    let picture = take_picture(&mut answer);
    let mut content = vec![ContentBlock::text(answer.to_canonical_text())];
    content.extend(picture.map(|png| ContentBlock::image(png, "image/png")));
    let mut told = if failed {
        CallToolResult::error(content)
    } else {
        CallToolResult::success(content)
    };
    told.structured_content = Some(to_serde(answer));
    told
}

/// An agent learns of a warning or an error without asking for the log.
fn add_new_problems(commands: &EditorCommands, answer: &mut Json, log_seen: &AtomicU64) {
    let problems = new_problems(commands.history(), log_seen.load(Ordering::Relaxed));
    log_seen.store(problems.last_sequence, Ordering::Relaxed);
    if answer.is_object() && !problems.lines.is_empty() {
        let told = json_object! { "lines": problems.lines, "omitted": problems.omitted };
        answer.set("new_log_problems", told);
    }
}

/// The picture goes beside the text and not into it: some clients pass that text to the model.
fn take_picture(answer: &mut Json) -> Option<String> {
    let capture = if answer.contains("observe") {
        answer.get_mut("observe")?.get_mut("capture")?
    } else {
        answer
    };
    let png = capture["png_base64"].as_str()?.to_owned();
    capture.remove("png_base64");
    Some(png)
}

/// Serves the client that started this process until it closes stdin or quits the engine.
pub fn serve_stdio(commands: &mut EditorCommands) -> Result<()> {
    let stopping = CancellationToken::new();
    let service = AgentService::new(commands, "mcp_stdio", stopping.clone());
    let engine = commands.handle();
    let stopped = stopping.clone();
    let network = Network::start(stopping, async move {
        let transport = rmcp::transport::io::stdio();
        // The end of the input cancels the token of this one client.
        let serving = stopped.child_token();
        let served = serve_directly_with_ct(service, transport, None, serving);
        _ = served.waiting().await;
        tokio::select! {
            () = stopped.cancelled() => {}
            _ = engine.run(EditorCommands::request_quit) => {}
        }
    })?;
    commands.serve_until_quit();
    drop(network);
    Ok(())
}

pub(crate) fn to_serde(value: Json) -> Value {
    match value {
        Json::Null => Value::Null,
        Json::Bool(value) => value.into(),
        Json::Integer(value) => value.into(),
        Json::Unsigned(value) => value.into(),
        Json::Number(value) => value.into(),
        Json::String(value) => value.into(),
        Json::Array(elements) => elements.into_iter().map(to_serde).collect(),
        Json::Object(members) => {
            let members = members.into_iter();
            Value::Object(members.map(|(key, value)| (key, to_serde(value))).collect())
        }
    }
}

pub(crate) fn from_serde(value: Value) -> Json {
    match value {
        Value::Null => Json::Null,
        Value::Bool(value) => value.into(),
        Value::Number(number) => {
            if let Some(value) = number.as_i64() {
                value.into()
            } else if let Some(value) = number.as_u64() {
                value.into()
            } else {
                number.as_f64().map_or(Json::Null, Json::from)
            }
        }
        Value::String(text) => text.into(),
        Value::Array(elements) => Json::Array(elements.into_iter().map(from_serde).collect()),
        Value::Object(members) => {
            let members = members.into_iter();
            Json::Object(
                members
                    .map(|(key, value)| (key, from_serde(value)))
                    .collect(),
            )
        }
    }
}
