//! Testing a multiplayer game on one PC.

use serde_json::json;

use crate::yard::{POST, Yard};

#[test]
fn a_play_of_several_people_needs_a_saved_scene() {
    let mut yard = Yard::with_prefabs();
    yard.move_to(POST, 1.0);
    yard.run("multiplayer_set_people", json!({ "people": 3 }));
    let refused = yard.refusal("sim_set_paused", json!({ "paused": false }));
    assert!(refused.contains("save it"), "{refused}");
    yard.refusal("sim_step", json!({}));
    assert!(yard.runtime().is_paused());

    let before = yard.run("multiplayer_set_people", json!({ "people": 1 }));
    assert_eq!(before["previous_people"], 3);
    yard.run("sim_step", json!({}));
    assert!(!yard.runtime().is_in_multiplayer_game());
    yard.refusal("multiplayer_set_people", json!({ "people": 0 }));
}

#[test]
fn the_line_is_made_worse_for_games_to_come_and_mended() {
    let mut yard = Yard::with_prefabs();
    let worse = json!({ "ping_ms": 100.0, "jitter_ms": 20.0, "loss_percent": 5.0 });
    yard.run("multiplayer_set_line", worse);
    yard.runtime_mut().host_game_on_this_pc(2).unwrap();
    let line = yard.run("engine_state", json!({ "part": "multiplayer" }))["line"].clone();
    assert_eq!(line["added_ping_ms"], 100.0);
    assert_eq!(line["jitter_ms"], 20.0);
    yard.run("multiplayer_set_line", json!({}));
    let line = yard.run("engine_state", json!({ "part": "multiplayer" }))["line"].clone();
    assert_eq!(line["added_ping_ms"], 0.0);
    assert_eq!(line["loss_percent"], 0.0);
    let measured = yard.run("perf_inspect", json!({}));
    assert_eq!(measured["multiplayer_sent_last_second"]["bytes"], 0);
    assert_eq!(line_role(&mut yard), "Host");
}

fn line_role(yard: &mut Yard) -> serde_json::Value {
    yard.run("engine_state", json!({ "part": "multiplayer" }))["role"].clone()
}

/// The program is a script, which Windows cannot start.
#[cfg(unix)]
#[test]
fn everyone_else_comes_with_the_play_and_leaves_with_it() {
    use std::os::unix::fs::PermissionsExt as _;
    use std::time::{Duration, Instant};

    use plana_platform::process::wait_for_process_exit;

    let mut yard = Yard::with_prefabs();
    let script = yard.folder.path().join("plana.sh");
    let started = yard.folder.path().join("started.txt");
    let program = format!(
        "#!/bin/sh\necho \"$$ $*\" >> '{}'\nexec sleep 60\n",
        started.display()
    );
    std::fs::write(&script, program).unwrap();
    std::fs::set_permissions(&script, std::fs::Permissions::from_mode(0o700)).unwrap();
    yard.commands_mut().set_program_of_others(script);
    let read_starts = |count| {
        let clock = Instant::now();
        loop {
            let told = std::fs::read_to_string(&started).unwrap_or_default();
            if told.lines().count() >= count {
                return told;
            }
            assert!(clock.elapsed() < Duration::from_secs(20), "{told}");
            std::thread::sleep(Duration::from_millis(5));
        }
    };

    yard.run("multiplayer_set_people", json!({ "people": 3 }));
    yard.commands_mut().step_frame().unwrap();
    assert!(!yard.runtime().is_in_multiplayer_game());
    yard.run("sim_set_paused", json!({ "paused": false }));
    yard.run("sim_step", json!({ "frames": 3 }));
    assert_eq!(line_role(&mut yard), "Host");
    let told = read_starts(2);
    let processes: Vec<u32> = told
        .lines()
        .map(|line| line.split(' ').next().unwrap().parse().unwrap())
        .collect();
    assert_eq!(processes.len(), 2);
    for part in [
        "--join localhost:",
        "--player Player 2",
        "--player Player 3",
    ] {
        assert!(told.contains(part), "{told}");
    }

    yard.run("sim_stop", json!({}));
    yard.commands_mut().step_frame().unwrap();
    assert!(!yard.runtime().is_in_multiplayer_game());
    for process in processes {
        assert!(wait_for_process_exit(process, Duration::from_secs(5)));
    }
    yard.run("sim_set_paused", json!({ "paused": false }));
    yard.run("sim_step", json!({}));
    assert_eq!(read_starts(4).lines().count(), 4);
}
