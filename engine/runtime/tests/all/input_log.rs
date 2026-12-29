use plana_core::json::Json;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_runtime::input_log::{InputLog, clear_negative_zeros};
use plana_world::input::actions::{ActionState, PointerState, ResolvedInputActions};

const TICK_SEC: f64 = 1.0 / 60.0;

fn id(text: &str) -> StringId {
    StringId::new(text)
}
fn idle() -> ResolvedInputActions {
    ResolvedInputActions::default()
}
fn walk(forward: f32) -> ResolvedInputActions {
    let mut actions = idle();
    actions.axes_2d.insert(id("move"), Vec2::new(0.0, forward));
    actions.axes_2d.insert(id("look"), Vec2::new(0.25, -0.1));
    actions.actions.insert(id("sprint"), DOWN);
    actions.axes.insert(id("throttle"), 0.3);
    actions
}
const DOWN: ActionState = ActionState {
    down: true,
    pressed: false,
    released: false,
};
const PRESSED: ActionState = ActionState {
    down: false,
    pressed: true,
    released: false,
};
const RELEASED: ActionState = ActionState {
    down: false,
    pressed: false,
    released: true,
};
fn log(ticks: &[(&ResolvedInputActions, f64)]) -> InputLog {
    let mut log = InputLog::default();
    for (actions, delta_sec) in ticks {
        assert!(log.append(actions, *delta_sec));
    }
    log
}
#[track_caller]
fn near(a: f64, b: f64) {
    assert!((a - b).abs() < 1.0e-9, "{a} is not {b}");
}

#[test]
fn equal_ticks_are_stored_once_and_read_back_bit_for_bit() {
    let mut jump = walk(0.7);
    jump.actions.insert(id("jump"), PRESSED);
    jump.actions.insert(id("sprint"), RELEASED);
    jump.active_context = id("Vehicle");
    jump.ui_overlay_active = true;
    jump.window_focused = false;
    jump.pointer = Some(PointerState {
        pixels: Vec2::new(12.5, 0.1),
        ray_origin: WorldPosition::new(1.0e6 + 0.1, -2.5, 1.0 / 3.0),
        ray_direction: Vec3::new(0.3, -0.7, -0.2).normalize(),
        over_ui: true,
    });
    let (mut idle, mut negative_zero) = (idle(), idle());
    let still = Vec2::new(-0.0, 0.0);
    idle.axes_2d.insert(id("move"), Vec2::ZERO);
    negative_zero.axes_2d.insert(id("move"), still);
    let walk = walk(1.0);
    let ticks = [
        (&walk, TICK_SEC),
        (&walk, TICK_SEC),
        (&walk, TICK_SEC),
        (&jump, 0.0),
        (&idle, TICK_SEC),
        (&negative_zero, TICK_SEC),
        (&walk, TICK_SEC * 0.25),
    ];
    let json = log(&ticks).to_json(TICK_SEC);
    assert_eq!(json.elements().len(), 4);
    let (first, second) = (&json[0], &json[1]);
    assert_eq!(first["count"].as_u64(), Some(3));
    assert_eq!(first["down"][0].as_str(), Some("sprint"));
    for key in ["sim_delta_sec", "context", "window_focused", "pointer"] {
        assert!(!first.contains(key), "{key}");
        assert!(second.contains(key), "{key}");
    }
    assert_eq!(second["pressed"][0].as_str(), Some("jump"));
    assert_eq!(second["released"][0].as_str(), Some("sprint"));
    assert_eq!(
        json[2].to_compact_text(),
        r#"{"axes_2d":{"move":[0.0,0.0]},"count":2}"#
    );

    let text = json.to_canonical_text();
    let read = InputLog::from_json(&Json::parse(text.as_bytes()).unwrap(), TICK_SEC).unwrap();
    assert_eq!(read.tick_count(), 7);
    for (index, (actions, delta_sec)) in ticks.iter().enumerate() {
        let tick = read.tick(index as u64).unwrap();
        assert_eq!(tick.actions, **actions, "tick {index}");
        assert_eq!(tick.delta_sec.to_bits(), delta_sec.to_bits());
        let x = tick.actions.axis_2d(id("move")).x;
        assert_eq!(x.to_bits(), (x + 0.0).to_bits());
    }
    assert!(read.tick(7).is_none());

    clear_negative_zeros(&mut negative_zero);
    assert_eq!(negative_zero.axis_2d(id("move")).x.to_bits(), 0);
}

#[test]
fn a_full_log_refuses_ticks_but_a_pause_does_not_fill_it() {
    let mut log = InputLog::with_limit(2);
    assert!(log.append(&walk(1.0), TICK_SEC));
    assert!(log.append(&walk(1.0), 0.0));
    assert!(log.append(&walk(1.0), 0.0));
    assert!(!log.is_full());
    assert!(log.append(&walk(1.0), TICK_SEC));
    assert!(log.is_full());
    assert!(!log.append(&walk(1.0), TICK_SEC));
    assert_eq!(log.tick_count(), 4);
    log.keep_first(2);
    assert!(!log.is_full());
}

#[test]
fn ticks_written_by_hand_are_checked() {
    let read = |text: &str| InputLog::from_json(&Json::parse(text.as_bytes()).unwrap(), TICK_SEC);
    for (ticks, problem) in [
        ("{}", "must be an array"),
        ("[1]", "ticks[0]"),
        (r#"[{"count": 1, "jump": true}]"#, "unknown key"),
        (r#"[{"count": 0}]"#, "count"),
        (
            r#"[{"count": 1}, {"count": 18446744073709551615}]"#,
            "ticks[1].count",
        ),
        (r#"[{"count": 1, "sim_delta_sec": -1.0}]"#, "sim_delta_sec"),
        (r#"[{"count": 1, "ui_overlay": 1}]"#, "ui_overlay"),
        (r#"[{"count": 1, "axes_2d": {"move": [1.0]}}]"#, "move"),
        (r#"[{"count": 1, "axes_2d": {"look": "left"}}]"#, "look"),
        (r#"[{"count": 1, "down": [1]}]"#, "down"),
        (r#"[{"count": 1, "pressed": "jump"}]"#, "pressed"),
        (
            r#"[{"count": 1, "pointer": {"pixels": [1.0, 2.0]}}]"#,
            "ray_origin",
        ),
        (r#"[{"count": 1, "axes": [1.0]}]"#, "axes"),
        (
            r#"[{"count": 1, "axes": {"throttle": "full"}}]"#,
            "throttle",
        ),
    ] {
        let error = read(ticks).expect_err(ticks);
        assert!(error.message.contains(problem), "{ticks}: {error}");
    }
    let script =
        r#"[{"count": 120, "axes_2d": {"move": [0.0, 1.0]}}, {"count": 1, "pressed": ["jump"]}]"#;
    let script = read(script).unwrap();
    assert_eq!(script.tick_count(), 121);
    assert!(
        script
            .tick(120)
            .unwrap()
            .actions
            .was_action_pressed(id("jump"))
    );
}

#[test]
fn a_game_time_has_its_tick_without_the_pause_after_it() {
    let (walk, idle) = (walk(1.0), idle());
    let log = log(&[
        (&walk, TICK_SEC),
        (&walk, TICK_SEC),
        (&walk, TICK_SEC),
        (&idle, 0.0),
        (&walk, TICK_SEC),
        (&walk, TICK_SEC),
        (&idle, TICK_SEC * 0.25),
    ]);
    for (ticks, time) in [(0, 0.0), (3, 3.0), (4, 3.0), (7, 5.25), (100, 5.25)] {
        near(log.time_sec(ticks), time * TICK_SEC);
    }
    for (time, ticks) in [
        (0.0, 0),
        (1.0, 1),
        (3.0, 3),
        (3.5, 5),
        (5.25, 7),
        (3600.0, 7),
    ] {
        assert_eq!(log.count_ticks_until(time * TICK_SEC), ticks, "{time}");
    }
}

#[test]
fn stepping_through_a_play_meets_every_tick_whatever_its_length() {
    let idle = idle();
    let log = log(&[(&idle, 0.25), (&idle, 0.25), (&idle, 0.5), (&idle, 0.5)]);
    for (from, to) in [(1.5, 1.0), (1.0, 0.5), (0.5, 0.25), (0.25, 0.0), (0.0, 0.0)] {
        near(log.previous_tick_sec(from), to);
    }
    for (from, to) in [(0.0, 0.25), (0.5, 1.0), (1.0, 1.5)] {
        near(log.next_tick_sec(from).unwrap(), to);
    }
    assert_eq!(log.next_tick_sec(1.5), None);
}

#[test]
fn a_log_lists_when_each_action_was_held_in_game_time() {
    let mut walk = idle();
    walk.axes_2d.insert(id("move"), Vec2::new(0.0, 1.0));
    let mut walk_and_fire = walk.clone();
    walk_and_fire.actions.insert(id("fire"), DOWN);
    let mut fire = idle();
    fire.actions.insert(id("fire"), DOWN);
    let mut jump = idle();
    jump.actions.insert(id("jump"), PRESSED);
    let idle = idle();
    let log = log(&[
        (&walk, TICK_SEC),
        (&walk_and_fire, TICK_SEC),
        (&fire, 0.0),
        (&fire, TICK_SEC),
        (&idle, TICK_SEC),
        (&jump, TICK_SEC),
        (&idle, TICK_SEC),
    ]);
    let spans = log.list_action_spans();
    let expected = [("move", 0.0, 2.0), ("fire", 1.0, 3.0), ("jump", 4.0, 4.0)];
    assert_eq!(spans.len(), expected.len());
    for (span, (action, start, end)) in spans.iter().zip(expected) {
        assert_eq!(span.action, id(action));
        near(span.start_sec, start * TICK_SEC);
        near(span.end_sec, end * TICK_SEC);
    }
}
