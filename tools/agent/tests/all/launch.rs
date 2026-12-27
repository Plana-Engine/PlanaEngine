use std::time::{Duration, Instant};

use clap::Parser;
use plana_agent::launch::{AgentOptions, FrameRun, RunEnd};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::platform::PlatformMode;

use crate::engine::TestEngine;
use crate::server::{Client, Door};

const READS: &str = r#"{"method":"engine_state"}"#;
const FAILS: &str = r#"{"method":"scene_open"}"#;

#[derive(Parser)]
struct Program {
    #[command(flatten)]
    agents: AgentOptions,
}

fn options(arguments: &[&str]) -> AgentOptions {
    let arguments = std::iter::once(&"plana").chain(arguments);
    Program::try_parse_from(arguments).unwrap().agents
}

fn run(arguments: &[&str], frames: FrameRun) -> (RunEnd, u64) {
    let mut engine = TestEngine::new();
    let options = options(arguments);
    let requests = options.read_requests().unwrap();
    let end = options.run(&mut engine.commands, &requests, frames);
    (end.unwrap(), engine.commands.runtime().stats().frames)
}

#[test]
fn a_failed_request_ends_the_run() {
    use FrameRun::{Count, OnRequest, UntilQuit};
    assert_eq!(run(&["--rpc", READS], OnRequest), (RunEnd::Done, 0));
    assert_eq!(run(&["--rpc", READS], Count(3)), (RunEnd::Done, 3));
    // A window that only answers requests closes after them.
    assert_eq!(run(&["--rpc", READS], UntilQuit), (RunEnd::Done, 0));
    let failed = (RunEnd::RequestFailed, 0);
    assert_eq!(run(&["--rpc", READS, "--rpc", FAILS], Count(3)), failed);
    let both = format!("[{READS},{FAILS}]");
    assert_eq!(run(&["--rpc", &both], Count(3)), failed);
}

#[test]
fn a_playtest_that_misses_its_goal_ends_the_run_as_failed() {
    let mut engine = TestEngine::new();
    let files = engine.folder.path().join("content/playtests");
    std::fs::create_dir_all(&files).unwrap();
    let mut run = |name: &str, frames: u64| {
        let step = r#"{"Do": "Step", "DurationSec": 0.1}"#;
        let check = format!(
            r#"{{"Tool": "perf_inspect", "Path": "/FramesExecuted", "AtLeast": {frames}}}"#
        );
        let text = format!(
            r#"{{"SchemaVersion": 1, "Title": "Frames", "Steps": [{step}], "Goal": [{check}]}}"#
        );
        std::fs::write(files.join(format!("{name}.playtest.json")), text).unwrap();
        let request = format!(
            r#"{{"method": "playtest_run", "params": {{"Path": "engine://playtests/{name}.playtest.json"}}}}"#
        );
        let options = AgentOptions::default();
        options
            .run(&mut engine.commands, &[request], FrameRun::OnRequest)
            .unwrap()
    };
    assert_eq!(run("reached", 1), RunEnd::Done);
    assert_eq!(run("missed", 6000), RunEnd::RequestFailed);
}

#[test]
fn a_file_of_requests_comes_after_those_of_the_command_line() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("requests.txt");
    std::fs::write(&file, "# looks around\n\n  second  \r\nthird\n").unwrap();
    let options = options(&["--rpc-file", file.to_str().unwrap(), "--rpc", "first"]);
    assert_eq!(
        options.read_requests().unwrap(),
        ["first", "second", "third"]
    );

    std::fs::remove_file(&file).unwrap();
    let error = options.read_requests().unwrap_err();
    assert!(error.message.contains("requests.txt"), "{error}");
}

#[test]
fn what_runs_on_request_is_told_by_the_options() {
    let told = |arguments: &[&str]| {
        let options = options(arguments);
        (options.takes_requests(), options.runs_on_request())
    };
    assert_eq!(told(&[]), (false, false));
    assert_eq!(told(&["--agent-port", "0"]), (false, true));
    for asks in [&["--mcp"][..], &["--rpc", READS], &["--rpc-file", "a.txt"]] {
        assert_eq!(told(asks), (true, true));
    }
}

/// Lets a client see the frames that go by within a moment, then ask the engine to quit.
fn frames_until_quit(frames: FrameRun) -> u64 {
    let mut engine = TestEngine::new();
    let options = options(&["--agent-port", "0"]);
    let commands = &mut engine.commands;
    let server = options.start_server(commands, PlatformMode::Headless);
    let server = server.unwrap().expect("a port is asked for");
    let door = Door::of(&server);
    std::thread::scope(|scope| {
        let client = scope.spawn(move || {
            let mut client = Client::new(&door);
            let mut count = || {
                let told = client.ask("perf_inspect", Json::object()).unwrap();
                told.get("result").get("FramesExecuted").as_u64().unwrap()
            };
            let end = Instant::now() + Duration::from_millis(200);
            while count() == 0 && Instant::now() < end {
                std::thread::sleep(Duration::from_millis(10));
            }
            let frames = count();
            client.ask("engine_quit", json_object! {}).unwrap();
            frames
        });
        let end = options.run(commands, &[], frames).unwrap();
        assert_eq!(end, RunEnd::Done);
        client.join().unwrap()
    })
}

#[test]
fn with_a_port_the_engine_runs_until_it_is_asked_to_quit() {
    assert_eq!(frames_until_quit(FrameRun::OnRequest), 0);
    assert!(frames_until_quit(FrameRun::UntilQuit) > 0);
}

#[test]
fn only_a_window_opens_a_port_by_itself() {
    let mut engine = TestEngine::new();
    let commands = &mut engine.commands;
    let mut opens = |mode| options(&[]).start_server(commands, mode).unwrap().is_some();
    assert!(!opens(PlatformMode::Headless));
    assert!(opens(PlatformMode::Window));
}
