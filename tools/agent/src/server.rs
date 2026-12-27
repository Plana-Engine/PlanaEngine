//! Lets the agents of this machine in: as lines of JSON-RPC, or as MCP over HTTP at `/mcp`, on one port. Both need the
//! token of the engine.

use std::convert::Infallible;
use std::net::{Ipv4Addr, SocketAddr};
use std::path::{Path, PathBuf};
use std::pin::pin;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::time::Duration;

use http::header::{AUTHORIZATION, CONNECTION, ORIGIN};
use http::{HeaderMap, HeaderValue, Method, Request, Response, StatusCode};
use http_body_util::combinators::BoxBody;
use http_body_util::{BodyExt, Empty};
use hyper::body::{Bytes, Incoming};
use hyper::server::conn::http1;
use hyper::service::service_fn;
use hyper_util::rt::TokioIo;
use log::{info, warn};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::{path_text, write_file_atomic};
use rmcp::service::serve_directly_with_ct;
use rmcp::transport::async_rw::AsyncRwTransport;
use rmcp::transport::streamable_http_server::session::never::NeverSessionManager;
use rmcp::transport::{StreamableHttpServerConfig, StreamableHttpService};
use tokio::io::{AsyncBufReadExt, AsyncReadExt, AsyncWriteExt, BufReader};
use tokio::net::TcpStream;
use tokio::sync::Semaphore;
use tokio::task::JoinSet;
use tokio::time::{sleep, timeout};
use tokio_util::sync::CancellationToken;

use crate::EditorCommands;
use crate::auth::{
    default_token_folder, is_token, new_token, remove_token, token_file, tool_catalog_file,
    write_token,
};
use crate::claim::{EngineClaim, HeldEngine};
use crate::json_rpc::failure;
use crate::mcp::{AgentService, describe_server};
use crate::network::Network;

/// Where MCP over HTTP is.
pub(crate) const MCP_PATH: &str = "/mcp";
const MAX_CONNECTIONS: usize = 16;
const MAX_LOGIN_BYTES: u64 = 4096;
const LOGIN_DEADLINE: Duration = Duration::from_secs(5);
const MAX_MESSAGE_BYTES: usize = 64 * 1024 * 1024;
/// For the answers that are on their way when the server stops.
const STOP_DEADLINE: Duration = Duration::from_secs(3);
const LOGIN_METHOD: &str = "agent.auth";
const LOGIN_REFUSED: i32 = -32001;
const ENGINE_HELD: i32 = -32002;

#[derive(Clone, Debug, Default)]
pub struct AgentServerConfig {
    /// 0 takes a free one.
    pub port: u16,
    /// `None` makes a new one.
    pub token: Option<String>,
    /// `None` is the folder in which clients look.
    pub token_folder: Option<PathBuf>,
    /// Under this name its agents edit, and only one that is told the port and the token finds the server. `None`
    /// writes both into the token folder, for every agent of this person.
    pub for_session: Option<String>,
}

/// Serves the agents that connect until it is dropped.
pub struct AgentServer {
    port: u16,
    /// `None` while it is for one session.
    token_file: Option<PathBuf>,
    gate: Arc<Gate>,
    network: Option<Network>,
}

impl AgentServer {
    pub fn start(commands: &mut EditorCommands, config: AgentServerConfig) -> Result<Self> {
        let failed = |error: std::io::Error| {
            Error::new(
                ErrorCode::IoFailed,
                format!(
                    "127.0.0.1:{} cannot be bound (another process may hold it): {error}",
                    config.port
                ),
            )
        };
        let address = SocketAddr::from((Ipv4Addr::LOCALHOST, config.port));
        let listener = std::net::TcpListener::bind(address).map_err(failed)?;
        listener.set_nonblocking(true).map_err(failed)?;
        let port = listener.local_addr().map_err(failed)?.port();

        let token = config.token.map_or_else(new_token, Ok)?;
        let mut announced = None;
        if config.for_session.is_none() {
            let folder = config.token_folder.unwrap_or_else(default_token_folder);
            announced = Some(announce(commands, &folder, port, &token)?);
        }

        let stopping = CancellationToken::new();
        let session = config.for_session.as_deref().unwrap_or("agent_port");
        let gate = Arc::new(Gate::new(commands, token, session, stopping.clone()));
        let entrance = gate.clone();
        let network = Network::start(stopping, async move {
            // Needs the runtime of the network thread.
            match tokio::net::TcpListener::from_std(listener) {
                Ok(listener) => entrance.let_in(listener).await,
                Err(error) => warn!("The agent server cannot listen: {error}"),
            }
        })?;
        info!("Listening on 127.0.0.1:{port}");
        Ok(Self {
            port,
            token_file: announced,
            gate,
            network: Some(network),
        })
    }

    pub fn port(&self) -> u16 {
        self.port
    }
    pub fn token(&self) -> &str {
        &self.gate.token
    }
    pub fn inspect(&self) -> Json {
        json_object! {
            "Subsystem": "plana_agent::AgentServer",
            "BoundPort": self.port,
            "TotalConnectionsAccepted": self.gate.accepted.load(Ordering::Relaxed),
            "RejectedConnections": self.gate.rejected.load(Ordering::Relaxed),
            "TokenFile": self.token_file.as_deref().map(path_text),
        }
    }
}

impl Drop for AgentServer {
    fn drop(&mut self) {
        self.network = None;
        if let Some(file) = &self.token_file {
            remove_token(file, &self.gate.token);
        }
    }
}

/// Returns the token file.
fn announce(
    commands: &mut EditorCommands,
    folder: &Path,
    port: u16,
    token: &str,
) -> Result<PathBuf> {
    let file = token_file(folder, port);
    write_token(&file, token).context("the agent token file cannot be written")?;
    let catalog = describe_server(commands).to_canonical_text();
    if let Err(error) = write_file_atomic(&tool_catalog_file(folder), catalog.as_bytes()) {
        warn!("Could not write the agent tool catalog: {error}");
    }
    Ok(file)
}

/// Decides who comes in.
struct Gate {
    token: String,
    claim: EngineClaim,
    /// Empty without one.
    game: String,
    service: AgentService,
    http: StreamableHttpService<AgentService, NeverSessionManager>,
    stopping: CancellationToken,
    accepted: AtomicU64,
    /// Closed before the client showed the token.
    rejected: AtomicU64,
}

impl Gate {
    fn new(
        commands: &EditorCommands,
        token: String,
        session: &str,
        stopping: CancellationToken,
    ) -> Self {
        let service = AgentService::new(commands, session, stopping.clone());
        let config = StreamableHttpServerConfig::default()
            .with_legacy_session_mode(false)
            .with_json_response(true)
            .with_max_request_body_bytes(MAX_MESSAGE_BYTES)
            .with_cancellation_token(stopping.clone());
        let for_request = service.clone();
        Self {
            token,
            claim: commands.claim().clone(),
            game: commands
                .runtime()
                .game_name()
                .unwrap_or_default()
                .to_owned(),
            service,
            http: StreamableHttpService::new(
                move || Ok(for_request.clone()),
                Arc::new(NeverSessionManager::default()),
                config,
            ),
            stopping,
            accepted: AtomicU64::new(0),
            rejected: AtomicU64::new(0),
        }
    }

    fn reject(&self) {
        self.rejected.fetch_add(1, Ordering::Relaxed);
    }

    async fn let_in(self: Arc<Self>, listener: tokio::net::TcpListener) {
        let places = Arc::new(Semaphore::new(MAX_CONNECTIONS));
        let mut clients = JoinSet::new();
        loop {
            let accepted = tokio::select! {
                () = self.stopping.cancelled() => break,
                accepted = listener.accept() => accepted,
            };
            while clients.try_join_next().is_some() {}
            let Ok((stream, _)) = accepted else {
                // Out of file handles, for example: some are free again soon.
                sleep(Duration::from_millis(50)).await;
                continue;
            };
            self.accepted.fetch_add(1, Ordering::Relaxed);
            let Ok(place) = places.clone().try_acquire_owned() else {
                self.reject();
                continue;
            };
            let gate = self.clone();
            clients.spawn(async move {
                gate.serve(stream).await;
                drop(place);
            });
        }
        let all_left = async { while clients.join_next().await.is_some() {} };
        _ = timeout(STOP_DEADLINE, all_left).await;
    }

    async fn serve(self: Arc<Self>, stream: TcpStream) {
        let mut first = [0];
        let speaks = tokio::select! {
            () = self.stopping.cancelled() => return,
            speaks = timeout(LOGIN_DEADLINE, stream.peek(&mut first)) => speaks,
        };
        match speaks {
            Ok(Ok(0) | Err(_)) => {}
            Ok(Ok(_)) if first[0].is_ascii_uppercase() => self.serve_http(stream).await,
            Ok(Ok(_)) => self.serve_lines(stream).await,
            Err(_) => self.reject(),
        }
    }

    async fn serve_lines(&self, stream: TcpStream) {
        let (read, mut write) = stream.into_split();
        let mut read = BufReader::new(read);
        let mut request = Vec::new();
        let mut login = (&mut read).take(MAX_LOGIN_BYTES);
        let line = tokio::select! {
            () = self.stopping.cancelled() => return,
            line = timeout(LOGIN_DEADLINE, login.read_until(b'\n', &mut request)) => line,
        };
        if !matches!(line, Ok(Ok(_))) || !request.ends_with(b"\n") {
            return self.reject();
        }
        let Some(login) = self.check_login(&request) else {
            return self.reject();
        };
        let (answer, held) = match login {
            Ok((answer, held)) => (answer, Some(held)),
            Err(refusal) => (refusal, None),
        };
        let line = answer.to_compact_text() + "\n";
        let sent = write.write_all(line.as_bytes()).await;
        let Some(_held) = held else {
            return self.reject();
        };
        if sent.is_ok() {
            let transport =
                AsyncRwTransport::new(read, write).with_max_line_length(MAX_MESSAGE_BYTES);
            let service = self.service.clone();
            let served =
                serve_directly_with_ct(service, transport, None, self.stopping.child_token());
            _ = served.waiting().await;
        }
    }

    /// The answer to the first line of a client, with the engine if it claims it; `None` when it is no request at all.
    fn check_login(
        &self,
        request: &[u8],
    ) -> Option<std::result::Result<(Json, Option<HeldEngine>), Json>> {
        let request = Json::parse(request).ok().filter(Json::is_object)?;
        let id = request.get("id");
        let refuse = |code, why| Some(Err(failure(id, code, why)));
        if request.get("method").as_str() != Some(LOGIN_METHOD) {
            return refuse(
                LOGIN_REFUSED,
                "authentication required: send agent.auth with the token first",
            );
        }
        let params = request.get("params");
        if !is_token(&self.token, params.str_or("Token", "")) {
            return refuse(LOGIN_REFUSED, "invalid agent token");
        }
        let mut held = None;
        if params.get("Claim").as_bool() == Some(true) {
            held = self.claim.take();
            if held.is_none() {
                return refuse(ENGINE_HELD, "another agent session holds this engine");
            }
        }
        let program = std::env::current_exe().unwrap_or_default();
        let result = json_object! {
            "Authenticated": true,
            "Executable": path_text(&program),
            "Game": self.game.as_str(),
        };
        let answer = json_object! { "jsonrpc": "2.0", "id": id.clone(), "result": result };
        Some(Ok((answer, held)))
    }

    async fn serve_http(self: Arc<Self>, stream: TcpStream) {
        let has_shown_token = AtomicBool::new(false);
        let service = service_fn(|request: Request<Incoming>| {
            let refusal = self.refuse_stranger(&request);
            has_shown_token.fetch_or(refusal.is_none(), Ordering::Relaxed);
            async {
                Ok::<_, Infallible>(match refusal {
                    Some(refusal) => refusal,
                    None => self.answer_http(request).await,
                })
            }
        });
        let connection = http1::Builder::new().serve_connection(TokioIo::new(stream), service);
        let mut connection = pin!(connection);
        tokio::select! {
            // It ended or broke off; either way the client is gone.
            _ = connection.as_mut() => return,
            () = sleep(LOGIN_DEADLINE) => {}
            () = self.stopping.cancelled() => {}
        }
        if !self.stopping.is_cancelled() {
            if !has_shown_token.load(Ordering::Relaxed) {
                return self.reject();
            }
            tokio::select! {
                _ = connection.as_mut() => return,
                () = self.stopping.cancelled() => {}
            }
        }
        connection.as_mut().graceful_shutdown();
        _ = connection.await;
    }

    /// Every request carries the token, and none from a web page runs.
    fn refuse_stranger<B>(&self, request: &Request<B>) -> Option<HttpAnswer> {
        let status = if request.headers().contains_key(ORIGIN) {
            StatusCode::FORBIDDEN
        } else if is_token(&self.token, bearer_token(request.headers())) {
            return None;
        } else {
            StatusCode::UNAUTHORIZED
        };
        self.reject();
        let mut answer = empty_answer(status);
        let headers = answer.headers_mut();
        headers.insert(CONNECTION, HeaderValue::from_static("close"));
        Some(answer)
    }

    async fn answer_http(&self, request: Request<Incoming>) -> HttpAnswer {
        if request.uri().path() != MCP_PATH {
            empty_answer(StatusCode::NOT_FOUND)
        } else if request.method() != Method::POST {
            empty_answer(StatusCode::METHOD_NOT_ALLOWED)
        } else {
            self.http.handle(request).await
        }
    }
}

type HttpAnswer = Response<BoxBody<Bytes, Infallible>>;

fn empty_answer(status: StatusCode) -> HttpAnswer {
    let mut answer = Response::new(Empty::new().boxed());
    *answer.status_mut() = status;
    answer
}

fn bearer_token(headers: &HeaderMap) -> &str {
    let value = headers
        .get(AUTHORIZATION)
        .and_then(|value| value.to_str().ok());
    let parts = value.and_then(|value| value.split_once(' '));
    parts
        .filter(|(scheme, _)| scheme.eq_ignore_ascii_case("bearer"))
        .map_or("", |(_, token)| token.trim())
}
