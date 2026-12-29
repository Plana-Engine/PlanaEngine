//! What the engine tells the AI by itself: files that failed to load, builds, restarts and crashes.

use std::collections::BTreeMap;
use std::time::Instant;

use plana_agent::ai_chat::attachments::PersonMessage;
use plana_agent::ai_chat::reload_notice::ReloadNotice;
use plana_agent::ai_chat::restart::{
    CameBack, RestartNote, build_failed_message, crash_message, swap_failed_message, swap_message,
};

fn problems(files: &[(&str, &str)]) -> BTreeMap<String, String> {
    let files = files.iter();
    files
        .map(|&(path, problem)| (path.to_owned(), problem.to_owned()))
        .collect()
}

#[track_caller]
fn assert_contains(text: &str, parts: &[&str]) {
    for part in parts {
        assert!(text.contains(part), "no '{part}' in: {text}");
    }
}

#[test]
fn a_failed_reload_wakes_an_idle_ai_once() {
    let mut notice = ReloadNotice::default();
    let mut now = Instant::now();
    // As the first frame that sees the problems, then once they have settled.
    let mut settle = |notice: &mut ReloadNotice, problems: &BTreeMap<_, _>, is_idle| {
        assert_eq!(notice.update(problems, is_idle, now), None);
        now += ReloadNotice::SETTLE_TIME;
        (notice.update(problems, is_idle, now), now)
    };
    let none = problems(&[]);
    let broken = problems(&[
        ("game://a.png", "unknown image type"),
        ("shader/b.slang", "syntax error"),
    ]);
    assert_eq!(settle(&mut notice, &none, true).0, None);
    let (told, now) = settle(&mut notice, &broken, false);
    assert_eq!(told, None);
    let told = notice.update(&broken, true, now).unwrap();
    let files = [
        "2 changed file(s)",
        "game://a.png: unknown image type",
        "shader/b.slang: syntax error",
    ];
    assert_contains(&told, &files);
    assert_eq!(settle(&mut notice, &broken, true).0, None);

    // A file that loads again and breaks again is news.
    assert_eq!(settle(&mut notice, &none, true).0, None);
    assert!(settle(&mut notice, &broken, true).0.is_some());

    // Fixes that keep failing stop waking the AI until the person writes.
    let third = problems(&[("game://a.png", "third problem")]);
    assert!(settle(&mut notice, &third, true).0.is_some());
    let fourth = problems(&[("game://a.png", "fourth problem")]);
    let (told, now) = settle(&mut notice, &fourth, true);
    assert_eq!(told, None);
    notice.note_person_message();
    assert!(notice.update(&fourth, true, now).is_some());
}

#[test]
fn the_ai_reads_what_a_build_and_a_swap_did() {
    let kept = swap_message(2.94, 471.0, &[]);
    let parts = [
        "without a restart; everything carried over.",
        "Times: build 2.9 s, swap 471 ms.",
    ];
    assert_contains(&kept, &parts);
    let lost = swap_message(2.94, 471.0, &["unsaved tuning 'render'".to_owned()]);
    assert_contains(
        &lost,
        &["could not take back", "\n- unsaved tuning 'render'\n"],
    );
    let goes_on = "the game goes on with the code it had";
    let refused = swap_failed_message("two systems have no order");
    assert_contains(&refused, &["two systems have no order", goes_on]);

    assert_contains(&build_failed_message("", 1.0), &["(no build output)"]);
    let failed = build_failed_message("error[E0425]: cannot find value\n", 12.4);
    assert_contains(&failed, &["FAILED (12 s)", goes_on, "cannot find value"]);
}

#[test]
fn a_long_build_output_keeps_its_last_whole_lines() {
    let tail = |output: &str| {
        let message = build_failed_message(output, 1.0);
        let (_, tail) = message.split_once("build output:\n").unwrap();
        tail.lines().map(str::to_owned).collect::<Vec<_>>()
    };
    let numbered: Vec<_> = (0..100).map(|line| format!("line {line}")).collect();
    let lines = tail(&numbered.join("\n"));
    assert_eq!((lines.len(), lines[0].as_str()), (60, "line 40"));
    let wide = "가".repeat(100);
    let wide: Vec<_> = (0..100).map(|line| format!("{line} {wide}")).collect();
    let lines = tail(&wide.join("\n"));
    assert_eq!(lines.len(), 19);
    assert!(lines[0].starts_with("81 "), "{}", lines[0]);
    assert_eq!(tail("one\ntwo"), ["one", "two"]);
}

#[test]
fn what_a_restart_hands_over_reaches_the_next_engine_once() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("프라나/restart.json");
    assert_eq!(RestartNote::take(&file).unwrap(), None);
    let quitting = RestartNote {
        scene: Some("game://scenes/a b.scene.json".to_owned()),
        fast_restart: Some("saved/fast_restart.json".into()),
        build_sec: 12.4,
        launched_unix_ms: 1_797_000_000_000,
        person_messages: vec![
            "총 쏴 봐".into(),
            PersonMessage {
                text: "고마워".to_owned(),
                files: vec!["/art/기획서 1.md".into()],
            },
        ],
    };
    quitting.write(&file).unwrap();
    assert_eq!(RestartNote::take(&file).unwrap(), Some(quitting));
    assert_eq!(RestartNote::take(&file).unwrap(), None);

    RestartNote::default().write(&file).unwrap();
    let empty = RestartNote::take(&file).unwrap();
    assert_eq!(empty, Some(RestartNote::default()));

    // A damaged note is told once too.
    std::fs::write(&file, "{").unwrap();
    RestartNote::take(&file).unwrap_err();
    assert_eq!(RestartNote::take(&file).unwrap(), None);
}

#[test]
fn the_ai_reads_how_a_restart_came_back() {
    let mut note = RestartNote {
        scene: Some("game://scenes/hotel.scene.json".to_owned()),
        fast_restart: Some("fast_restart.json".into()),
        build_sec: 12.4,
        ..RestartNote::default()
    };
    let mut back = CameBack {
        start_sec: 3.5,
        restore_ms: 41.0,
        game: Ok(vec![
            "Door.old_flag: no such field in this build".to_owned(),
        ]),
        old_engine_was_stopped: false,
    };
    let message = note.message(&back);
    let parts = [
        "hotel.scene.json where the game was, except",
        "\n- Door.old_flag: no such field in this build\n",
        "Times: build 12 s, start 3.5 s, restore 41 ms.",
    ];
    assert_contains(&message, &parts);
    assert!(!message.contains("stopped it"));

    back.old_engine_was_stopped = true;
    back.game = Ok(Vec::new());
    let message = note.message(&back);
    assert_contains(&message, &["everything carried over", "stopped it"]);

    back.game = Err("scene file not found".to_owned());
    let message = note.message(&back);
    let parts = ["started from its saved file", "(scene file not found)"];
    assert_contains(&message, &parts);

    note.fast_restart = None;
    note.scene = None;
    assert_contains(
        &note.message(&back),
        &["in an empty scene (the scene starts"],
    );
}

#[test]
fn the_ai_reads_the_crash_report_of_the_run_before() {
    let folder = tempfile::tempdir().unwrap();
    let report = folder.path().join("plana_20260101_000000_7.txt");
    let top = "[FATAL][Crash] access violation\n  #0 plana!boom (boom.rs:12)\n";
    std::fs::write(&report, format!("{top}{}", ".".repeat(20000))).unwrap();
    let message = crash_message(Some(&report));
    let parts = [
        "#0 plana!boom (boom.rs:12)",
        "plana_20260101_000000_7.txt",
        "engine_rebuild_restart",
    ];
    assert_contains(&message, &parts);
    assert!(message.len() < 14000);
    assert_contains(&crash_message(None), &["left no report"]);
}
