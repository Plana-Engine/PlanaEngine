//! Scenarios of the samples, and scenarios written here to fail in one way each.

use first_person_sample::FirstPersonSample;
use plana_core::error::Result;
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_physics::character::CharacterMovement;
use plana_platform::process::find_executable_on_path;
use plana_world::components::Transform;
use showcase::Showcase;
use third_person_sample::ThirdPersonSample;

use crate::engine::TestEngine;

const TICK_SEC: f64 = 1.0 / 60.0;
const JUMP_BLOCKS: &str = "game://playtests/jump_blocks.playtest.json";
const CROUCHED: &str = "/entities/0/components/CharacterMovementRuntime/using_crouch_shape";

fn third_person() -> TestEngine {
    TestEngine::playing(Box::new(ThirdPersonSample), |_| {})
}
fn showcase(level: &str) -> TestEngine {
    TestEngine::playing(Box::new(Showcase), |config| {
        config.scene = Some(format!("game://scenes/{level}.scene.json"));
    })
}

fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).expect("the test writes right JSON")
}
fn number(value: &Json) -> f64 {
    value.as_f64().expect("a number")
}
fn reason(report: &Json) -> &str {
    let reason = report["failure"]["reason"].as_str();
    reason.unwrap_or_else(|| panic!("no failure in {}", report.to_compact_text()))
}
#[track_caller]
fn assert_passed(report: &Json) {
    assert_eq!(
        report["passed"].as_bool(),
        Some(true),
        "{}",
        report.to_compact_text()
    );
    assert!(!report.contains("failure"));
}

fn run(engine: &mut TestEngine, path: &str) -> Result<Json> {
    engine.call("playtest_run", json_object! { "path": path })
}
fn run_written(engine: &mut TestEngine, scenario: &Json) -> Result<Json> {
    repeat_written(engine, scenario, 1)
}

fn repeat_written(engine: &mut TestEngine, scenario: &Json, runs: u32) -> Result<Json> {
    let path = "capture/written.playtest.json";
    let files = engine.commands.runtime().files();
    files.write(path, &scenario.to_canonical_text()).unwrap();
    engine.call("playtest_run", json_object! { "path": path, "runs": runs })
}

fn crouched(wanted: bool) -> Json {
    parse(&format!(
        r#"{{"tool": "world_query", "params": {{"name": "PlayerMannequin"}}, "path": "{CROUCHED}", "equals": {wanted}}}"#
    ))
}
fn game_state(compare: &str, state: &str) -> Json {
    parse(&format!(
        r#"{{"tool": "engine_state", "params": {{"part": "game"}}, "path": "/game_state", "{compare}": "{state}"}}"#
    ))
}
fn store_door_open() -> Json {
    parse(
        r#"{"tool": "world_query", "params": {"name": "StoreDoor"}, "path": "/entities/0/components/Door/open", "equals": true}"#,
    )
}

/// A scenario with these steps, written as the elements of a JSON array.
fn scenario(steps: &str, goal: Json) -> Json {
    json_object! {
        "schema_version": 1, "title": "a test", "steps": parse(&format!("[{steps}]")), "goal": vec![goal],
    }
}

#[test]
fn playtests_keep_the_edited_level_on_every_run() {
    let mut engine = third_person();
    let scene = engine.commands.runtime().scene_path().unwrap().to_owned();
    let params = parse(r#"{"uuid":"Riser2","components":{"Transform":{"position":[0,20,-7]}}}"#);
    engine.call("entity_patch", params).unwrap();
    let goal = parse(
        r#"{"tool":"world_query","params":{"name":"Riser2"},"path":"/entities/0/components/Transform/position/1","equals":20.0}"#,
    );
    let mut test = scenario(r#"{"do":"Step","duration_sec":0.1}"#, goal);
    let repeated = repeat_written(&mut engine, &test, 2).unwrap();
    assert_passed(&repeated);
    for run in repeated["soak"]["runs"].elements() {
        assert_eq!(run["scene"].as_str(), Some(scene.as_str()));
        assert_eq!(run["unsaved_scene_edit_entities"].as_u64(), Some(1));
    }
    test.set("scene", scene);
    assert_passed(&run_written(&mut engine, &test).unwrap());
    let report = run(&mut engine, JUMP_BLOCKS).unwrap();
    assert_eq!(report["passed"].as_bool(), Some(false));
    assert!(number(&report["goal"].elements()[1]["actual"]) < 1.1);
    assert_eq!(engine.commands.runtime().scene_edits().len(), 1);
}

#[test]
fn a_soak_reapplies_the_original_edits_without_carrying_the_steps_into_the_next_run() {
    let mut engine = third_person();
    engine
        .call("entity_spawn", json_object! { "name": "BeforeTest" })
        .unwrap();
    let steps = r#"{"do":"Call","tool":"entity_spawn","params":{"name":"DuringTest"}},
                  {"do":"Step","duration_sec":0.01}"#;
    let goal = parse(
        r#"{"tool":"world_query","params":{"name_contains":"Test"},"path":"/matched_count","equals":2}"#,
    );
    let report = repeat_written(&mut engine, &scenario(steps, goal), 2).unwrap();
    assert_passed(&report);
    for run in report["soak"]["runs"].elements() {
        assert_eq!(run["unsaved_scene_edit_entities"].as_u64(), Some(1));
    }
    assert_eq!(engine.commands.runtime().scene_edits().len(), 2);
}

#[test]
fn an_edit_between_ticks_is_not_discarded_by_the_next_run() {
    use plana_agent::{EditSource, EditorCommands, FrameTool};
    use plana_runtime::runtime::StartedFrame;

    #[derive(Default)]
    struct EditOnce {
        edited: bool,
    }
    impl FrameTool for EditOnce {
        fn before_ticks(&mut self, commands: &mut EditorCommands, _: &StartedFrame) {
            if self.edited {
                return;
            }
            self.edited = true;
            let params = json_object! { "name": "EditedWhilePlaying" };
            commands
                .invoke("entity_spawn", &params, &EditSource::Person)
                .unwrap();
        }
        fn before_shown(&mut self, _: &mut EditorCommands, _: &StartedFrame) {}
        fn show_screenshot_outcome(&mut self, _: &mut EditorCommands, _: Result<String>) {}
    }
    let mut engine = third_person();
    engine
        .commands
        .set_frame_tool(Some(Box::<EditOnce>::default()));
    let test = scenario(r#"{"do":"Step","duration_sec":0.01}"#, crouched(false));
    let report = repeat_written(&mut engine, &test, 2).unwrap();
    assert_eq!(report["soak"]["runs_completed"].as_u64(), Some(1));
    assert!(reason(&report).contains("edited"));
    assert_eq!(engine.commands.runtime().scene_edits().len(), 1);
}

#[test]
fn playtests_never_replace_unsaved_work_with_another_scene() {
    let mut engine = showcase("interaction");
    let before = engine.commands.runtime().scene_generation();
    engine
        .call("entity_spawn", json_object! { "name": "Pending" })
        .unwrap();
    let mut test = scenario(r#"{"do":"Step","duration_sec":0.1}"#, store_door_open());
    test.set("scene", "game://scenes/escape.scene.json");
    let report = run_written(&mut engine, &test).unwrap();
    assert!(reason(&report).contains("unsaved"), "{}", reason(&report));
    assert!(report["goal"].is_empty());
    assert!(!report.contains("scene"));
    assert_eq!(report["frames"].as_u64(), Some(0));
    assert_eq!(engine.commands.runtime().scene_generation(), before);
    assert_eq!(engine.commands.runtime().scene_edits().len(), 1);
}

#[test]
fn playtests_start_without_the_previous_runs_held_trigger() {
    let mut engine = TestEngine::playing(Box::new(FirstPersonSample), |_| {});
    let shot = parse(
        r#"{"tool":"world_query","params":{"name":"Gun"},"path":"/entities/0/components/ProjectileLauncher/shots_fired","equals":1}"#,
    );
    let test = scenario(
        r#"{"do":"Step","duration_sec":0.01,"input":{"actions":["primary_action"]}}"#,
        shot,
    );
    let report = repeat_written(&mut engine, &test, 3).unwrap();
    assert_passed(&report);
    assert_eq!(report["frames"].as_u64(), Some(3));
}

#[test]
fn playtests_catch_a_one_tick_press_between_steering_updates() {
    use plana_runtime::config::HeadlessClock;
    let press = r#"{"tool":"engine_state","params":{"part":"input"},"path":"/actions_pressed","equals":["jump"]}"#;
    let mut fail = scenario(
        r#"{"do":"Step","duration_sec":0.1,"input":{"actions":["jump"]}}"#,
        crouched(false),
    );
    fail.set("fail_if", vec![parse(press)]);
    let wait = scenario(
        &format!(
            r#"{{"do":"WaitUntil","check":{press},"max_sec":0.1,"input":{{"actions":["jump"]}}}}"#
        ),
        parse(press),
    );
    for hz in [60.0, 30.0, 144.0] {
        let make = || {
            TestEngine::playing(Box::new(ThirdPersonSample), |config| {
                config.headless_clock = HeadlessClock::FrameSec(1.0 / hz);
            })
        };
        let failed = run_written(&mut make(), &fail).unwrap();
        assert!(reason(&failed).starts_with("fail_if[0]"));
        let waited = run_written(&mut make(), &wait).unwrap();
        assert_passed(&waited);
        for report in [&failed, &waited] {
            assert!((number(&report["sim_sec"]) - TICK_SEC).abs() < 1e-6);
        }
    }
}

#[test]
fn the_third_person_scenario_hops_onto_the_higher_block() {
    let report = run(&mut third_person(), JUMP_BLOCKS).unwrap();
    assert_passed(&report);
    assert_eq!(report["scenario"].as_str(), Some(JUMP_BLOCKS));
    let steps = report["steps"].elements();
    assert_eq!(steps.len(), 4);
    assert!(steps.iter().all(|step| step["ok"].as_bool() == Some(true)));
    assert_eq!(steps[2]["do"].as_str(), Some("MoveTo"));
    assert_eq!(report["goal"].elements()[0]["actual"].as_bool(), Some(true));
    assert!(number(&report["sim_sec"]) > 1.0);
    let budget = &report["frame_budget"];
    for key in ["target_frame_ms", "tick_budget_ms", "average_tick_ms"] {
        assert!(number(&budget[key]) > 0.0, "{key}");
    }
    assert!(report["performance"].contains("slowest_recent_frame"));
}

#[test]
fn the_first_person_scenario_knocks_the_crates() {
    let mut engine = TestEngine::playing(Box::new(FirstPersonSample), |_| {});
    let report = run(&mut engine, "game://playtests/knock_crates.playtest.json").unwrap();
    assert_passed(&report);
    assert_eq!(report["goal"].elements().len(), 2);
}

fn assert_level_is_played_to_its_end(level: &str) {
    let path = format!("game://playtests/{level}.playtest.json");
    assert_passed(&run(&mut showcase(level), &path).unwrap());
}

#[test]
fn the_interaction_level_is_played_to_its_end() {
    assert_level_is_played_to_its_end("interaction");
}

#[test]
fn the_ai_level_is_played_to_its_end() {
    assert_level_is_played_to_its_end("ai");
}

#[test]
fn the_marsh_is_played_to_its_end() {
    plana_playtest::cook_files_of("showcase", &["terrains/marsh.terrain.json"]);
    assert_level_is_played_to_its_end("marsh");
}

#[test]
fn the_sequence_level_is_played_to_its_end() {
    if find_executable_on_path("ffmpeg").is_none() {
        println!("SKIP: ffmpeg, which cooks the video of the level, is not on PATH");
        return;
    }
    plana_playtest::cook_files_of("showcase", &["videos/magic_film.mp4"]);
    assert_level_is_played_to_its_end("sequence");
}

#[test]
fn the_sound_level_is_played_to_its_end() {
    assert_level_is_played_to_its_end("sound");
}

#[test]
fn the_escape_level_is_played_to_its_end_again_and_again() {
    let mut engine = showcase("escape");
    let path = "game://playtests/escape.playtest.json";
    // The first run ends in the yard, which is another scene.
    assert_passed(&run(&mut engine, path).unwrap());
    let twice = engine.call("playtest_run", json_object! { "path": path, "runs": 2 });
    let report = twice.unwrap();
    assert_passed(&report);
    let soak = &report["soak"];
    assert_eq!(soak["runs_passed"].as_u64(), Some(2));
    assert_eq!(soak["entity_count_stable"].as_bool(), Some(true));
}

#[test]
fn the_report_shows_what_the_steps_read_on_the_way() {
    let is_crouched = crouched(true).to_compact_text();
    let read = format!(
        r#"{{"do": "Call", "label": "standing", "tool": "world_query", "params": {{"name": "PlayerMannequin"}}, "path": "{CROUCHED}"}}"#
    );
    let steps = format!(
        r#"{{"do": "Step", "duration_sec": 0.2}},
        {read},
        {{"do": "WaitUntil", "check": {is_crouched}, "input": {{"actions": ["crouch"]}}, "max_sec": 2}},
        {{"do": "Check", "check": {is_crouched}}},
        {{"do": "Call", "tool": "world_query", "params": {{"name": "PlayerMannequin"}}}}"#
    );
    let report = run_written(&mut third_person(), &scenario(&steps, crouched(true))).unwrap();
    assert_passed(&report);
    let steps = report["steps"].elements();
    let actual = |index: usize| steps[index].get("actual").and_then(Json::as_bool);
    assert_eq!(steps[1]["label"].as_str(), Some("standing"));
    assert_eq!(number(&steps[1]["sim_sec"]), 0.0);
    assert_eq!(actual(1), Some(false));
    assert_eq!(actual(2), Some(true));
    assert_eq!(actual(3), Some(true));
    assert!(!steps[0].contains("actual") && !steps[4].contains("actual"));

    let missing = read.replace(CROUCHED, "/entities/0/nothing");
    let report = run_written(&mut third_person(), &scenario(&missing, crouched(false))).unwrap();
    assert_eq!(report["failure"]["step"].as_u64(), Some(0));
    assert!(reason(&report).contains("/entities/0/nothing"));
}

#[test]
fn a_missed_goal_names_no_step() {
    let scenario = scenario(r#"{"do": "Step", "duration_sec": 0.2}"#, crouched(true));
    let report = run_written(&mut third_person(), &scenario).unwrap();
    assert_eq!(report["passed"].as_bool(), Some(false));
    assert_eq!(
        report["goal"].elements()[0]["actual"].as_bool(),
        Some(false)
    );
    assert_eq!(report["steps"].elements()[0]["ok"].as_bool(), Some(true));
    assert!(!report["failure"].contains("step"));
}

#[test]
fn fail_if_ends_the_run_at_the_step_where_it_turns_true() {
    let steps = r#"{"do": "Step", "duration_sec": 0.2}, {"do": "Step", "duration_sec": 0.2}"#;
    let mut scenario = scenario(steps, crouched(false));
    scenario.set("fail_if", vec![crouched(false)]);
    let report = run_written(&mut third_person(), &scenario).unwrap();
    assert_eq!(report["passed"].as_bool(), Some(false));
    assert_eq!(report["failure"]["step"].as_u64(), Some(0));
    assert!(reason(&report).starts_with("fail_if[0] is true"));
    assert_eq!(report["steps"].elements().len(), 1);
}

#[test]
fn a_malformed_scenario_is_refused_before_anything_runs() {
    let mut engine = third_person();
    let frames = engine.commands.runtime().stats().frames;
    let step = r#"{"do": "Step", "duration_sec": 0.1}"#;
    let mut two_compares = crouched(true);
    two_compares.set("not_equals", false);
    let mut no_slash = crouched(true);
    no_slash.set("path", "Entities/0");
    let mut no_goal = scenario(step, crouched(true));
    no_goal.set("goal", Json::array());
    let cases = [
        (
            scenario(
                r#"{"do": "Step", "duration_sec": 0.1, "secs": 1}"#,
                crouched(true),
            ),
            "secs",
        ),
        (scenario(r#"{"do": "Jump"}"#, crouched(true)), "Jump"),
        (scenario(step, two_compares), "exactly one of"),
        (scenario(step, no_slash), "JSON Pointer"),
        (
            scenario(r#"{"do": "Call", "tool": "playtest_run"}"#, crouched(true)),
            "another scenario",
        ),
        (scenario(r#"{"do": "MoveTo"}"#, crouched(true)), "position"),
        (no_goal, "goal"),
    ];
    for (case, problem) in cases {
        let error = run_written(&mut engine, &case).unwrap_err();
        assert!(error.message.contains(problem), "{problem}: {error}");
    }
    assert!(run(&mut engine, "game://scenes/third_person_sample.scene.json").is_err());
    let no_runs = json_object! { "path": JUMP_BLOCKS, "runs": 0 };
    assert!(engine.call("playtest_run", no_runs).is_err());
    assert_eq!(engine.commands.runtime().stats().frames, frames);
}

#[test]
fn a_check_reads_with_a_query_tool_only() {
    let mut engine = third_person();
    let frames = engine.commands.runtime().stats().frames;
    let step = r#"{"do": "Step", "duration_sec": 0.1}"#;
    for tool in ["playtest_run", "sim_step", "entity_patch", "no_such_tool"] {
        let named = json_object! { "tool": tool, "path": "/frames_executed", "at_least": 0 };
        let text = named.to_compact_text();
        let mut fail_if = scenario(step, crouched(false));
        fail_if.set("fail_if", vec![named.clone()]);
        let cases = [
            scenario(step, named),
            fail_if,
            scenario(
                &format!(r#"{{"do": "Check", "check": {text}}}"#),
                crouched(false),
            ),
            scenario(
                &format!(r#"{{"do": "WaitUntil", "check": {text}}}"#),
                crouched(false),
            ),
        ];
        for case in cases {
            let error = run_written(&mut engine, &case).unwrap_err();
            assert!(error.message.contains(&format!("'{tool}'")), "{error}");
        }
    }
    assert_eq!(engine.commands.runtime().stats().frames, frames);
}

/// To the door of the store, then a look at the point and one second of "interact".
fn use_what_is_at(point: &str) -> String {
    let is_playing = game_state("equals", "Playing").to_compact_text();
    format!(
        r#"{{"do": "Step", "duration_sec": 0.1, "press_repeatedly": ["interact"]}},
        {{"do": "Check", "check": {is_playing}}},
        {{"do": "MoveTo", "position": [-2.0, 0.0, -2.2], "input": {{"keys": ["KeyW"]}}}},
        {{"do": "Step", "duration_sec": 0.3}},
        {{"do": "LookAt", "position": {point}}},
        {{"do": "Step", "duration_sec": 1.0, "input": {{"actions": ["interact"]}}}},
        {{"do": "Check", "check": {}}}"#,
        store_door_open().to_compact_text()
    )
}

#[test]
fn interacting_opens_the_door_that_the_player_looks_at() {
    let mut engine = showcase("interaction");
    let caught = json_object! { "next": "Caught" };
    let world = &mut engine.commands.runtime_mut().world;
    world
        .send_request_json("GameStateChangeRequest", &caught)
        .unwrap();
    engine.commands.step_frame().unwrap();

    let steps = format!(
        r#"{{"do": "Step", "duration_sec": 0.1}}, {},
        {{"do": "LookAt", "entity": "StoreDoor"}},
        {{"do": "Call", "tool": "engine_state", "params": {{"part": "game"}}}}"#,
        use_what_is_at("[-2.0, 1.1, -3.5]")
    );
    let mut scenario = scenario(&steps, store_door_open());
    let doors = r#"{"tool": "world_query", "params": {"with_components": ["Door"]}, "path": "/entities", "at_least": 2}"#;
    scenario.set("goal", vec![store_door_open(), parse(doors)]);
    scenario.set("scene", "game://scenes/interaction.scene.json");
    scenario.set("fail_if", vec![game_state("equals", "Caught")]);
    assert_passed(&run_written(&mut engine, &scenario).unwrap());
}

#[test]
fn interacting_while_looking_away_leaves_the_door_shut() {
    let scenario = scenario(&use_what_is_at("[-2.0, 3.0, 20.0]"), store_door_open());
    let report = run_written(&mut showcase("interaction"), &scenario).unwrap();
    assert_eq!(report["failure"]["step"].as_u64(), Some(6));
    let expected = "world_query /entities/0/components/Door/open is false, wanted equals true";
    assert_eq!(reason(&report), expected);
    assert_eq!(
        report["goal"].elements()[0]["actual"].as_bool(),
        Some(false)
    );
}

#[test]
fn a_failed_check_says_the_value_and_a_failed_move_the_distance() {
    let mut engine = showcase("interaction");
    let is_not_playing = game_state("not_equals", "Playing").to_compact_text();
    let check = format!(r#"{{"do": "Check", "check": {is_not_playing}}}"#);
    let report = run_written(
        &mut engine,
        &scenario(&check, game_state("equals", "Playing")),
    )
    .unwrap();
    let expected = r#"engine_state /game_state is "Playing", wanted not_equals "Playing""#;
    assert_eq!(reason(&report), expected);

    let step =
        r#"{"do": "MoveTo", "entity": "StoreDoor", "input": {"keys": ["KeyW"]}, "max_sec": 0.3}"#;
    let report = run_written(
        &mut engine,
        &scenario(step, game_state("equals", "Playing")),
    )
    .unwrap();
    assert!(
        reason(&report).starts_with("did not get within 0.3 m in 0.3 s"),
        "{}",
        reason(&report)
    );
}

fn feet(engine: &TestEngine) -> WorldPosition {
    let world = &engine.commands.runtime().world;
    let player = world.find_by_name("PlayerMannequin").unwrap();
    assert!(world.get::<CharacterMovement>(player).is_some());
    world.expect::<Transform>(player).position
}

/// Runs to the foot of the first riser: the report, how many frames the move took, and where the character stood then.
fn run_to_riser(max_sec: f64) -> (Json, u64, WorldPosition) {
    let mut engine = third_person();
    let steps = format!(
        r#"{{"do": "Step", "duration_sec": 0.5}},
        {{"do": "MoveTo", "position": [0.0, 0.0, -3.5], "input": {{"move_axis": [0.0, 1.0]}}, "max_sec": {max_sec}}}"#
    );
    let report = run_written(&mut engine, &scenario(&steps, crouched(false))).unwrap();
    let moved_sec = number(&report["steps"].elements()[1]["sim_sec"]);
    (report, (moved_sec / TICK_SEC).round() as u64, feet(&engine))
}

#[test]
fn a_move_is_judged_after_the_last_frame_that_max_sec_allows() {
    const LOOK_AGAIN_FRAMES: u64 = 6;
    let (free, arrival, _) = run_to_riser(10.0);
    assert_passed(&free);
    assert!(arrival >= 2 * LOOK_AGAIN_FRAMES, "{arrival} frames");

    let (exact, frames, _) = run_to_riser(arrival as f64 * TICK_SEC);
    assert_passed(&exact);
    assert_eq!(frames, arrival);

    let allowed = arrival - LOOK_AGAIN_FRAMES;
    let (short, frames, feet) = run_to_riser(allowed as f64 * TICK_SEC);
    assert_eq!(frames, allowed);
    let place = format!("at [{:.2}, {:.2}, {:.2}]", feet.x, feet.y, feet.z);
    assert!(
        reason(&short).ends_with(&place),
        "{} / {place}",
        reason(&short)
    );
}

#[test]
fn a_wait_never_runs_past_max_sec_and_judges_its_last_frame() {
    const ALLOWED_FRAMES: u64 = 3;
    for (frames_later, is_in_time) in [(ALLOWED_FRAMES, true), (ALLOWED_FRAMES + 1, false)] {
        let mut engine = third_person();
        let wanted = engine.commands.runtime().stats().frames + frames_later;
        let step = format!(
            r#"{{"do": "WaitUntil", "max_sec": 0.05, "check": {{"tool": "engine_state", "params": {{"part": "runtime"}},
            "path": "/stats/frames_executed", "at_least": {wanted}}}}}"#
        );
        let report = run_written(&mut engine, &scenario(&step, crouched(false))).unwrap();
        assert_eq!(report["passed"].as_bool(), Some(is_in_time));
        assert_eq!(report["frames"].as_u64(), Some(ALLOWED_FRAMES));
        if !is_in_time {
            assert!(reason(&report).contains(" stayed "), "{}", reason(&report));
        }
    }
}

#[test]
fn seconds_are_simulated_ones_at_any_frame_rate_paused_or_not() {
    use plana_runtime::config::HeadlessClock;
    for frames_per_sec in [30.0, 144.0] {
        for paused in [false, true] {
            let mut engine = TestEngine::playing(Box::new(ThirdPersonSample), |config| {
                config.headless_clock = HeadlessClock::FrameSec(1.0 / frames_per_sec);
            });
            engine.commands.runtime_mut().set_paused(paused);
            let before = engine.commands.runtime().tick();
            let scenario = scenario(r#"{"do": "Step", "duration_sec": 1.0}"#, crouched(false));
            let report = run_written(&mut engine, &scenario).unwrap();
            let ticks = engine.commands.runtime().tick() - before;
            assert_eq!(
                ticks, 60,
                "{frames_per_sec} frames per second, paused {paused}"
            );
            assert!((number(&report["sim_sec"]) - 1.0).abs() < 1e-6);
        }
    }
}

#[test]
fn a_path_that_names_nothing_is_an_error_and_not_null() {
    let mut engine = third_person();
    let typo = "/entities/0/components/CharacterMovementRuntime/using_crouch_shap";
    for compare in [r#""not_equals": true"#, r#""equals": null"#] {
        let step = format!(
            r#"{{"do": "Check", "check": {{"tool": "world_query", "params": {{"name": "PlayerMannequin"}}, "path": "{typo}", {compare}}}}}"#
        );
        let report = run_written(&mut engine, &scenario(&step, crouched(false))).unwrap();
        let expected = format!("world_query {typo}: the path names nothing in the result");
        assert_eq!(reason(&report), expected);
    }
    let step = r#"{"do": "Check", "check": {"tool": "engine_state", "params": {"part": "game"}, "path": "/game_state", "equals": null}}"#;
    assert_passed(&run_written(&mut engine, &scenario(step, crouched(false))).unwrap());
}

#[test]
fn a_soak_starts_every_run_with_the_scene_anew() {
    let mut engine = third_person();
    let params = json_object! { "path": JUMP_BLOCKS, "runs": 3 };
    let report = engine.call("playtest_run", params).unwrap();
    assert_passed(&report);
    let soak = &report["soak"];
    for count in ["runs_requested", "runs_completed", "runs_passed"] {
        assert_eq!(soak[count].as_u64(), Some(3), "{count}");
    }
    assert_eq!(soak["entity_count_stable"].as_bool(), Some(true));
    let runs = soak["runs"].elements();
    assert_eq!(runs.len(), 3);
    for run in runs {
        assert_eq!(run["frames"], runs[0]["frames"]);
        assert_eq!(run["alive_entities"], runs[0]["alive_entities"]);
    }
}

#[test]
fn a_soak_needs_a_scene_to_start_again() {
    let mut engine = TestEngine::new();
    let check = json_object! { "tool": "engine_state", "path": "", "not_equals": Json::Null };
    let written = scenario(r#"{"do": "Step", "duration_sec": 0.1}"#, check);
    let path = "capture/soak.playtest.json";
    let files = engine.commands.runtime().files();
    files.write(path, &written.to_canonical_text()).unwrap();
    let params = json_object! { "path": path, "runs": 2 };
    let error = engine.call("playtest_run", params).unwrap_err();
    assert!(error.message.contains("needs a loaded scene"), "{error}");
}
