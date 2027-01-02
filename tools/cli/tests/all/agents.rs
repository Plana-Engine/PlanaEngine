//! The program as an agent starts it.

use std::io::{BufRead, BufReader, Write};
use std::net::TcpStream;
use std::path::Path;
use std::process::{Command, Output, Stdio};

use plana_agent::auth::{TOKEN_FOLDER_VARIABLE, read_token, token_file};
use plana_agent::launch::FrameRun;
use plana_core::json::Json;
use plana_core::json_object;
use tempfile::TempDir;

use crate::{config, parse};

/// Runs without content, so that nothing has to be cooked.
pub fn plana(folder: &Path) -> Command {
    let mut plana = Command::new(env!("CARGO_BIN_EXE_plana"));
    plana.env(TOKEN_FOLDER_VARIABLE, folder.join("agent"));
    for (option, name) in [
        ("--content-root", "content"),
        ("--save-dir", "saves"),
        ("--capture-dir", "captures"),
    ] {
        let folder = folder.join(name);
        std::fs::create_dir_all(&folder).unwrap();
        plana.arg(option).arg(folder);
    }
    plana
}

fn output(arguments: &[&str]) -> Output {
    let folder = TempDir::new().unwrap();
    plana(folder.path()).args(arguments).output().unwrap()
}

fn answers(output: &[u8]) -> Vec<Json> {
    let lines = output.split(|byte| *byte == b'\n');
    let lines = lines.filter(|line| !line.is_empty());
    lines.map(|line| Json::parse(line).unwrap()).collect()
}

pub fn request(id: i32, method: &str, params: Json) -> String {
    json_object! { "jsonrpc": "2.0", "id": id, "method": method, "params": params }
        .to_compact_text()
}

#[test]
fn how_long_it_runs_is_told_by_the_options() {
    let frames = |arguments| parse(arguments).frame_run();
    assert_eq!(frames(""), FrameRun::UntilQuit);
    assert_eq!(frames("--frames 3"), FrameRun::Count(3));
    assert_eq!(frames("--frame-rate 144"), FrameRun::Count(1));
    assert_eq!(frames("--rpc {}"), FrameRun::OnRequest);
    assert_eq!(frames("--agent-port 0"), FrameRun::OnRequest);
    assert_eq!(frames("--agent-port 0 --frames 3"), FrameRun::Count(3));
    assert_eq!(frames("--agent-port 0 --frames 0"), FrameRun::UntilQuit);
    assert_eq!(frames("--agent-port 0 --window"), FrameRun::UntilQuit);
    assert_eq!(frames("--agent-port 0 --real-time"), FrameRun::UntilQuit);
    let hosts = "--agent-port 0 --host 0";
    assert_eq!(frames(hosts), FrameRun::UntilQuit);
}

#[test]
fn a_window_for_an_agent_plays_the_same_game_each_time() {
    assert_eq!(config("--window").random_seed, None);
    let repeated = config("--frames 1").random_seed;
    assert!(repeated.is_some());
    assert_eq!(config("--window --rpc {}").random_seed, repeated);
    assert_eq!(config("--rpc {} --seed 7").random_seed, Some(7));
}

#[test]
fn content_check_and_play_reject_the_same_tuning_before_simulation() {
    let folder = TempDir::new().unwrap();
    let content = folder.path().join("content");
    std::fs::create_dir_all(content.join("tuning")).unwrap();
    std::fs::write(
        content.join("tuning/unknown.json"),
        r#"{"schema_version":1}"#,
    )
    .unwrap();
    let scenario = r#"{"schema_version":1,"title":"Start","steps":[{"do":"Step","duration_sec":0.1}],
        "goal":[{"tool":"world_query","path":"/matched_count","at_least":0}]}"#;
    std::fs::write(content.join("start.playtest.json"), scenario).unwrap();
    let run = |args: &[&str]| {
        let game = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../samples/template_3d/content");
        let mut program = plana(folder.path());
        program
            .args(["--game", "template_3d", "--game-content-root"])
            .arg(game);
        program.args(args).output().unwrap()
    };
    let check = request(1, "content_check", Json::object());
    let answer = run(&["--rpc", &check]);
    let reports = answers(&answer.stdout);
    let problems = reports[0]["result"]["problems"].elements();
    let path = "engine://tuning/unknown.json";
    let problem = problems
        .iter()
        .find(|p| p["path"].as_str() == Some(path))
        .unwrap();
    let diagnostic = format!("{path}: {}", problem["error"].as_str().unwrap());
    let launched = run(&["--frames", "1"]);
    assert_eq!(launched.status.code(), Some(1), "{launched:?}");
    assert!(
        String::from_utf8_lossy(&launched.stderr).contains(&diagnostic),
        "{launched:?}"
    );
    for (tool, params) in [
        (
            "playtest_run",
            json_object! { "path": "engine://start.playtest.json" },
        ),
        ("sim_step", json_object! { "frames": 1 }),
        ("sim_set_paused", json_object! { "paused": false }),
    ] {
        let output = run(&["--rpc", &request(1, tool, params)]);
        assert_eq!(output.status.code(), Some(5), "{output:?}");
        let answer = &answers(&output.stdout)[0]["error"];
        assert!(
            answer.str_or("message", "").contains(&diagnostic),
            "{tool}: {answer:?}"
        );
    }
}

#[test]
fn content_checks_include_playtests_at_both_entry_points() {
    let folder = TempDir::new().unwrap();
    let ui = folder.path().join("content/ui");
    std::fs::create_dir_all(&ui).unwrap();
    std::fs::write(ui.join("default_styles.json"), "{}").unwrap();
    let mut program = plana(folder.path());
    let clean = program.arg("--content-check").output().unwrap();
    assert!(clean.status.success(), "{clean:?}");
    std::fs::write(folder.path().join("content/broken.playtest.json"), "{").unwrap();
    let checked = program.output().unwrap();
    assert_eq!(checked.status.code(), Some(1), "{checked:?}");
    assert!(String::from_utf8_lossy(&checked.stdout).contains("engine://broken.playtest.json"));
    let rpc = request(1, "content_check", Json::object());
    let checked = plana(folder.path()).args(["--rpc", &rpc]).output().unwrap();
    assert_eq!(checked.status.code(), Some(5), "{checked:?}");
    let report = &answers(&checked.stdout)[0]["result"];
    assert_eq!(report["passed"].as_bool(), Some(false));
    assert_eq!(
        report["problems"].elements()[0]["path"].as_str(),
        Some("engine://broken.playtest.json")
    );
    for args in [
        &["--content-check", "--rpc", &rpc][..],
        &["--content-check", "--rpc-file", "requests.json"],
        &["--content-check", "--agent-port", "0"],
        &["--content-check", "--mcp"],
    ] {
        let refused = output(args);
        assert_eq!(refused.status.code(), Some(2), "{refused:?}");
    }
}

#[test]
fn the_exit_code_says_whether_the_requests_succeeded() {
    let step = request(1, "sim_step", json_object! { "frames": 3 });
    let state = request(2, "engine_state", Json::object());
    let done = output(&["--rpc", &step, "--rpc", &state]);
    assert_eq!(done.status.code(), Some(0), "{done:?}");
    let ids = answers(&done.stdout);
    let ids: Vec<_> = ids
        .iter()
        .map(|answer| (answer["id"].as_i64(), answer.get("result").is_some()))
        .collect();
    assert_eq!(ids, [(Some(1), true), (Some(2), true)]);

    let unknown = request(1, "no_such_command", Json::object());
    let failed = output(&["--rpc", &unknown, "--rpc", &state]);
    assert_eq!(failed.status.code(), Some(5), "{failed:?}");
    assert_eq!(answers(&failed.stdout).len(), 1);

    let missing = output(&["--rpc-file", "no_such_file.txt"]);
    assert_eq!(missing.status.code(), Some(2), "{missing:?}");
}

#[test]
fn it_serves_mcp_until_its_input_ends() {
    let folder = TempDir::new().unwrap();
    let mut command = plana(folder.path());
    let command = command.arg("--mcp").stderr(Stdio::null());
    let command = command.stdin(Stdio::piped()).stdout(Stdio::piped());
    let mut engine = command.spawn().unwrap();
    let hello = json_object! {
        "protocolVersion": "2025-06-18",
        "capabilities": Json::object(),
        "clientInfo": json_object! { "name": "test", "version": "1" },
    };
    let call = json_object! { "name": "engine_state", "arguments": Json::object() };
    let mut input = engine.stdin.take().unwrap();
    for message in [
        request(1, "initialize", hello),
        r#"{"jsonrpc":"2.0","method":"notifications/initialized"}"#.to_owned(),
        request(2, "tools/call", call),
    ] {
        writeln!(input, "{message}").unwrap();
    }
    let mut lines = BufReader::new(engine.stdout.take().unwrap()).lines();
    for id in [1, 2] {
        let answer = Json::parse(lines.next().unwrap().unwrap().as_bytes()).unwrap();
        assert_eq!(answer["id"].as_i64(), Some(id), "{answer:?}");
        assert!(answer.get("result").is_some(), "{answer:?}");
    }
    drop(input);
    assert!(engine.wait().unwrap().success());
}

#[test]
fn it_serves_a_port_until_an_agent_quits_it() {
    let folder = TempDir::new().unwrap();
    let mut command = plana(folder.path());
    let command = command
        .args(["--agent-port", "0"])
        .stdout(Stdio::null())
        .stderr(Stdio::piped());
    let mut engine = command.spawn().unwrap();
    let mut log = BufReader::new(engine.stderr.take().unwrap()).lines();
    let port: u16 = log
        .find_map(|line| {
            Some(
                line.unwrap()
                    .split_once("Listening on 127.0.0.1:")?
                    .1
                    .to_owned(),
            )
        })
        .expect("the log names the port")
        .parse()
        .unwrap();
    let rest = std::thread::spawn(move || log.count());

    let token = read_token(&token_file(&folder.path().join("agent"), port)).unwrap();
    let mut client = BufReader::new(TcpStream::connect(("127.0.0.1", port)).unwrap());
    let mut ask = |method, params| {
        let message = request(1, method, params) + "\n";
        client.get_mut().write_all(message.as_bytes()).unwrap();
        let mut answer = String::new();
        client.read_line(&mut answer).unwrap();
        let answer = Json::parse(answer.as_bytes()).unwrap();
        assert!(answer.get("result").is_some(), "{answer:?}");
    };
    ask("agent.auth", json_object! { "token": token });
    ask("sim_step", json_object! { "frames": 2 });
    ask("engine_quit", Json::object());
    assert!(engine.wait().unwrap().success());
    rest.join().unwrap();
}
