use std::process::Command;
use std::sync::atomic::AtomicBool;
use std::time::{Duration, Instant};

use plana_core::error::ErrorCode;
use plana_platform::process::{
    ChildProcess, FinishedProcess, launch, process_memory_bytes, run, run_to_end,
};

use crate::wait_for;

static NEVER: AtomicBool = AtomicBool::new(false);

/// Runs a line in the system's own shell.
fn shell(line: &str) -> Command {
    let (program, option) = if cfg!(windows) {
        ("cmd", "/c")
    } else {
        ("/bin/sh", "-c")
    };
    let mut command = Command::new(program);
    command.args([option, line]);
    command
}

#[test]
fn a_program_that_cannot_start_is_named() {
    let missing = || Command::new("/no/such/program.exe");
    let launched = launch(missing()).unwrap_err();
    let started = ChildProcess::start(missing()).err().unwrap();
    for error in [
        launched,
        started,
        run(missing(), &NEVER, || ()).unwrap_err(),
    ] {
        assert_eq!(error.code, ErrorCode::IoFailed);
        assert!(
            error
                .message
                .starts_with("'/no/such/program.exe' cannot be started: "),
            "{error}"
        );
    }
}

#[test]
fn a_run_returns_all_that_the_program_wrote_and_its_exit_code() {
    let line = if cfg!(windows) {
        "echo one& echo two& echo bad>&2& exit 3"
    } else {
        "echo one; echo two; echo bad >&2; cat; exit 3"
    };
    let finished = run(shell(line), &NEVER, || ()).unwrap();
    assert_eq!(finished.exit_code, 3);
    assert_eq!(finished.output_lines, ["one", "two"]);
    assert_eq!(finished.error_lines, ["bad"]);
    assert_eq!(
        run_to_end(shell(line), &NEVER, || ()).unwrap_err().message,
        "bad"
    );
    assert_eq!(
        run_to_end(shell("exit 3"), &NEVER, || ())
            .unwrap_err()
            .message,
        "exit code 3"
    );
    run_to_end(shell("exit 0"), &NEVER, || ()).unwrap();
}

#[test]
fn a_run_can_be_stopped() {
    let start = Instant::now();
    let stop = AtomicBool::new(false);
    let line = if cfg!(windows) {
        "ping -n 60 127.0.0.1"
    } else {
        "sleep 60"
    };
    let stopped = run(shell(line), &stop, || {
        stop.store(true, std::sync::atomic::Ordering::Relaxed);
    });
    assert_eq!(stopped.unwrap_err().code, ErrorCode::Cancelled);
    assert!(start.elapsed() < Duration::from_secs(30));
}

#[test]
fn dropping_a_child_reaches_a_process_that_it_left_behind() {
    let start = Instant::now();
    let line = if cfg!(windows) {
        "start /b ping -n 60 127.0.0.1& exit 3"
    } else {
        "sleep 60 & exit 3"
    };
    let mut child = ChildProcess::start(shell(line)).unwrap();
    wait_for(|| (!child.is_running()).then_some(()));
    assert_eq!(
        child.exit_code(),
        None,
        "what it left behind may still write"
    );
    drop(child);
    assert!(start.elapsed() < Duration::from_secs(30));
}

#[cfg(unix)]
#[test]
fn a_program_that_does_not_exit_by_itself_is_stopped() {
    use plana_platform::process::{stop_process, wait_for_process_exit};
    let mut child = ChildProcess::start(shell("echo $$; exec sleep 60")).unwrap();
    let program = wait_for(|| child.take_output_lines().pop())
        .parse()
        .unwrap();
    assert!(!wait_for_process_exit(program, Duration::from_millis(1)));
    assert!(stop_process(program));
    assert!(wait_for_process_exit(program, Duration::ZERO));
    assert_eq!(wait_for(|| child.exit_code()), 128 + 9);
}

#[cfg(windows)]
#[test]
fn a_program_that_does_not_exit_by_itself_is_stopped() {
    use plana_platform::process::{stop_process, wait_for_process_exit};
    let mut command = Command::new("ping");
    command
        .args(["-n", "60", "127.0.0.1"])
        .stdout(std::process::Stdio::null());
    let program = launch(command).unwrap();
    assert!(!wait_for_process_exit(program, Duration::from_millis(1)));
    assert!(stop_process(program));
    assert!(wait_for_process_exit(program, Duration::ZERO));
}

#[cfg(windows)]
#[test]
fn a_batch_file_runs_with_its_arguments() {
    let folder = crate::temporary_folder();
    let script = folder.path().join("a tool.cmd");
    crate::put(&script, "@echo [%~1][%~2]\r\n");
    let mut command = Command::new(script);
    command.args(["one two", "three"]);
    assert_eq!(
        run(command, &NEVER, || ()).unwrap().output_lines,
        ["[one two][three]"]
    );
}

#[cfg(unix)]
#[test]
fn a_child_gets_every_byte_also_when_it_reads_late() {
    let mut child = ChildProcess::start(shell("sleep 0.2; test $(wc -c) -eq 3000000")).unwrap();
    child.write(&vec![b'a'; 3_000_000]).unwrap();
    child.close_input();
    assert_eq!(wait_for(|| child.exit_code()), 0);
}

#[test]
fn the_systems_count_the_memory_of_this_process() {
    assert!(process_memory_bytes().unwrap() > 1 << 20);
}

#[test]
fn an_engine_that_failed_is_quoted_from_its_first_error_on() {
    let mut done = FinishedProcess {
        exit_code: 3,
        output_lines: vec!["[INFO][Cli] starts".to_owned()],
        error_lines: vec![
            "[ERROR][Cli] the name is bad".to_owned(),
            "use small letters".to_owned(),
        ],
    };
    assert_eq!(done.engine_error(), "the name is bad\nuse small letters");
    done.output_lines.clear();
    done.error_lines.clear();
    assert_eq!(done.engine_error(), "exit code 3");
}

#[test]
fn a_cargo_that_failed_is_quoted_from_its_first_error_on() {
    let lines = [
        "warning: before it",
        "error: the cause",
        "warning: after it",
    ];
    let mut done = FinishedProcess {
        exit_code: 101,
        output_lines: Vec::new(),
        error_lines: lines.map(str::to_owned).to_vec(),
    };
    assert_eq!(done.cargo_error(), "error: the cause\nwarning: after it");
    done.error_lines.truncate(1);
    assert_eq!(done.cargo_error(), "warning: before it");
}
