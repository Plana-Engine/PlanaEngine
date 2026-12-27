use std::fmt::Write as _;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpStream;
use std::path::PathBuf;
use std::time::{Duration, Instant};

use plana_agent::server::{AgentServer, AgentServerConfig};
use plana_agent::{EditorCommands, EngineHandle};
use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

/// What a client finds out about a running engine.
pub struct Door {
    port: u16,
    token: String,
}

impl Door {
    pub fn of(server: &AgentServer) -> Self {
        Self {
            port: server.port(),
            token: server.token().to_owned(),
        }
    }
}

/// Quits the engine when the clients are done, or when one of them panicked.
struct QuitAtEnd(EngineHandle);
impl Drop for QuitAtEnd {
    fn drop(&mut self) {
        let network = tokio::runtime::Builder::new_current_thread().build();
        network
            .expect("a runtime")
            .block_on(self.0.run(EditorCommands::request_quit));
    }
}

/// Runs the clients on a thread of their own while the engine serves them, and gives what the server counted.
pub fn with_server(clients: impl FnOnce(&Door) + Send) -> Json {
    let mut engine = TestEngine::new();
    let config = AgentServerConfig {
        token_folder: Some(engine.folder.path().join("agent")),
        ..AgentServerConfig::default()
    };
    let server = AgentServer::start(&mut engine.commands, config).unwrap();
    let door = Door::of(&server);
    let quit = QuitAtEnd(engine.commands.handle());
    std::thread::scope(|scope| {
        scope.spawn(move || {
            let _quit = quit;
            clients(&door);
        });
        engine.commands.serve_until_quit();
    });
    server.inspect()
}

pub struct Client {
    stream: BufReader<TcpStream>,
}

impl Client {
    pub fn unknown(door: &Door) -> Self {
        let stream = TcpStream::connect(("127.0.0.1", door.port)).expect("the server listens");
        let deadline = Some(Duration::from_secs(20));
        stream.set_read_timeout(deadline).unwrap();
        Self {
            stream: BufReader::new(stream),
        }
    }

    pub fn new(door: &Door) -> Self {
        let mut client = Self::unknown(door);
        let answer = client.log_in(json_object! { "Token": &door.token });
        let answer = answer.expect("the server answers");
        let accepted = answer.get("result").get("Authenticated");
        assert_eq!(accepted.as_bool(), Some(true), "{answer:?}");
        client
    }

    fn log_in(&mut self, params: Json) -> Option<Json> {
        self.ask("agent.auth", params)
    }

    /// `None` when the server hangs up instead.
    pub fn ask(&mut self, method: &str, params: Json) -> Option<Json> {
        self.send(json_object! { "jsonrpc": "2.0", "id": 7, "method": method, "params": params });
        self.receive()
    }

    pub fn send(&mut self, message: Json) {
        self.send_text(&(message.to_compact_text() + "\n"));
    }
    fn send_text(&mut self, text: &str) {
        // A server that hung up shows in the answer.
        _ = self.stream.get_mut().write_all(text.as_bytes());
    }

    pub fn receive(&mut self) -> Option<Json> {
        let mut line = String::new();
        let read = self.stream.read_line(&mut line).ok()?;
        (read > 0).then(|| Json::parse(line.as_bytes()).expect("the answer is JSON"))
    }

    fn receive_everything(mut self) -> String {
        let mut text = Vec::new();
        _ = self.stream.read_to_end(&mut text);
        String::from_utf8(text).expect("the answer is text")
    }
}

fn code_of(answer: &Json) -> Option<i64> {
    answer.get("error").get("code").as_i64()
}

#[test]
fn only_a_client_with_the_token_comes_in() {
    let counted = with_server(|door| {
        assert_eq!(door.token.len(), 64);
        let mut wrong = Client::unknown(door);
        let answer = wrong.log_in(json_object! { "Token": "f".repeat(64) });
        assert_eq!(code_of(&answer.unwrap()), Some(-32001));
        assert!(wrong.ask("log_read", Json::object()).is_none());

        let mut hasty = Client::unknown(door);
        let answer = hasty.ask("engine_quit", Json::object()).unwrap();
        assert_eq!(code_of(&answer), Some(-32001));
        assert_eq!(answer.get("id").as_i64(), Some(7));
        assert!(hasty.receive().is_none());

        let mut endless = Client::unknown(door);
        let long = json_object! { "Token": "a".repeat(8192) };
        assert!(endless.log_in(long).is_none());

        let mut garbled = Client::unknown(door);
        garbled.send_text("\r\nPOST / HTTP/1.1\r\n\r\n");
        assert!(garbled.receive().is_none());

        let mut client = Client::new(door);
        let read = client.ask("log_read", Json::object()).unwrap();
        assert!(read.get("result").contains("Lines"), "{read:?}");
        let unknown = client.ask("no_such_command", Json::object()).unwrap();
        assert_eq!(code_of(&unknown), Some(-32601));
    });
    assert_eq!(counted.get("RejectedConnections").as_u64(), Some(4));
    assert_eq!(counted.get("TotalConnectionsAccepted").as_u64(), Some(5));
}

#[test]
fn one_agent_can_hold_the_engine() {
    with_server(|door| {
        let claim = || json_object! { "Token": &door.token, "Claim": true };
        let mut first = Client::unknown(door);
        let answer = first.log_in(claim()).unwrap();
        let program = answer
            .get("result")
            .str_or("Executable", "")
            .to_ascii_lowercase();
        assert_ne!(program, "");
        assert_eq!(answer.get("result").get("Game").as_str(), Some(""));

        let refused = Client::unknown(door).log_in(claim()).unwrap();
        assert_eq!(code_of(&refused), Some(-32002));
        Client::new(door);

        drop(first);
        let start = Instant::now();
        while !Client::unknown(door)
            .log_in(claim())
            .unwrap()
            .contains("result")
        {
            assert!(start.elapsed() < Duration::from_secs(10));
            std::thread::sleep(Duration::from_millis(5));
        }
    });
}

#[test]
fn a_program_with_the_token_can_use_http() {
    let counted = with_server(|door| {
        // The status line and the body of the answer.
        let request = |first_line: &str, headers: &str, body: &str| {
            let mut client = Client::unknown(door);
            let mut text = format!("{first_line} HTTP/1.1\r\nHost: 127.0.0.1\r\n{headers}");
            _ = write!(
                text,
                "Accept: application/json, text/event-stream\r\nContent-Type: application/json\r\n\
                 Connection: close\r\nContent-Length: {}\r\n\r\n{body}",
                body.len()
            );
            client.send_text(&text);
            let answer = client.receive_everything();
            let (head, body) = answer.split_once("\r\n\r\n").unwrap_or((&answer, ""));
            let status = head.lines().next().unwrap_or_default().to_owned();
            (status, body.to_owned())
        };
        let mine = format!("authorization: Bearer {}\r\n", door.token);
        let call = r#"{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"log_read","arguments":{}}}"#;

        let (status, body) = request("POST /mcp", &mine, call);
        assert_eq!(status, "HTTP/1.1 200 OK", "{body}");
        let answer = Json::parse(body.as_bytes()).unwrap();
        let result = answer.get("result");
        assert!(
            result.get("structuredContent").contains("Lines"),
            "{answer:?}"
        );

        let long = call.replace(
            "{}",
            &format!(r#"{{"Contains":"{}"}}"#, "n".repeat(100_000)),
        );
        assert_eq!(request("POST /mcp", &mine, &long).0, "HTTP/1.1 200 OK");
        let notification = r#"{"jsonrpc":"2.0","method":"notifications/initialized"}"#;
        let (status, _) = request("POST /mcp", &mine, notification);
        assert_eq!(status, "HTTP/1.1 202 Accepted");
        let (status, _) = request("GET /mcp", &mine, "{}");
        assert_eq!(status, "HTTP/1.1 405 Method Not Allowed");
        let (status, _) = request("POST /other", &mine, call);
        assert_eq!(status, "HTTP/1.1 404 Not Found");

        let quit = call.replace("log_read", "engine_quit");
        let wrong = format!("Authorization: Bearer {}\r\n", "f".repeat(64));
        let (status, _) = request("POST /mcp", &wrong, &quit);
        assert_eq!(status, "HTTP/1.1 401 Unauthorized");
        let web_page = format!("{mine}Origin: https://example.invalid\r\n");
        let (status, _) = request("POST /mcp", &web_page, &quit);
        assert_eq!(status, "HTTP/1.1 403 Forbidden");
    });
    assert_eq!(counted.get("RejectedConnections").as_u64(), Some(2));
}

#[test]
fn the_server_stops_while_a_client_is_idle() {
    let mut engine = TestEngine::new();
    let folder: PathBuf = engine.folder.path().join("agent");
    let config = AgentServerConfig {
        token_folder: Some(folder.clone()),
        ..AgentServerConfig::default()
    };
    let server = AgentServer::start(&mut engine.commands, config).unwrap();
    let door = Door {
        port: server.port(),
        token: server.token().to_owned(),
    };
    let token_file = folder.join(format!("{}.token", door.port));
    let written = std::fs::read_to_string(&token_file).unwrap();
    assert_eq!(written, door.token);

    let mut idle = Client::new(&door);
    let _silent = Client::unknown(&door);
    // Nobody runs the engine, so this stays unanswered until the server stops.
    idle.send(json_object! { "jsonrpc": "2.0", "id": 1, "method": "log_read" });
    let start = Instant::now();
    drop(server);
    assert!(start.elapsed() < Duration::from_secs(2));
    assert!(!token_file.exists());
}

#[test]
fn a_server_says_why_it_cannot_start() {
    let mut engine = TestEngine::new();
    let folder = engine.folder.path().to_owned();
    let mut start = |port, folder: PathBuf| {
        let config = AgentServerConfig {
            port,
            token_folder: Some(folder),
            ..AgentServerConfig::default()
        };
        AgentServer::start(&mut engine.commands, config)
    };
    let first = start(0, folder.join("first")).unwrap();
    let error = start(first.port(), folder.join("second"))
        .err()
        .expect("the port is taken");
    assert!(error.message.contains("cannot be bound"), "{error}");
    std::fs::write(folder.join("blocked"), "not a folder").unwrap();
    let error = start(0, folder.join("blocked"))
        .err()
        .expect("the token has no place");
    assert!(error.message.contains("cannot be written"), "{error}");
}

#[test]
fn a_server_for_one_session_is_not_announced() {
    let mut engine = TestEngine::new();
    let folder = engine.folder.path().join("agent");
    let config = AgentServerConfig {
        token_folder: Some(folder.clone()),
        for_session: Some("ai_chat".to_owned()),
        ..AgentServerConfig::default()
    };
    let server = AgentServer::start(&mut engine.commands, config).unwrap();
    let door = Door {
        port: server.port(),
        token: server.token().to_owned(),
    };
    let _knows_the_token = Client::new(&door);
    assert!(!folder.exists());
}
