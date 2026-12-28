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
const CROUCHED: &str = "/Entities/0/Components/CharacterMovementRuntime/UsingCrouchShape";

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
    let reason = report["Failure"]["Reason"].as_str();
    reason.unwrap_or_else(|| panic!("no failure in {}", report.to_compact_text()))
}
#[track_caller]
fn assert_passed(report: &Json) {
    assert_eq!(
        report["Passed"].as_bool(),
        Some(true),
        "{}",
        report.to_compact_text()
    );
    assert!(!report.contains("Failure"));
}

fn run(engine: &mut TestEngine, path: &str) -> Result<Json> {
    engine.call("playtest_run", json_object! { "Path": path })
}
fn run_written(engine: &mut TestEngine, scenario: &Json) -> Result<Json> {
    let path = "capture/written.playtest.json";
    let files = engine.commands.runtime().files();
    files.write(path, &scenario.to_canonical_text()).unwrap();
    run(engine, path)
}

fn crouched(wanted: bool) -> Json {
    parse(&format!(
        r#"{{"Tool": "world_query", "Params": {{"Name": "PlayerMannequin"}}, "Path": "{CROUCHED}", "Equals": {wanted}}}"#
    ))
}
fn game_state(compare: &str, state: &str) -> Json {
    parse(&format!(
        r#"{{"Tool": "engine_state", "Params": {{"Part": "game"}}, "Path": "/GameState", "{compare}": "{state}"}}"#
    ))
}
fn store_door_open() -> Json {
    parse(
        r#"{"Tool": "world_query", "Params": {"Name": "StoreDoor"}, "Path": "/Entities/0/Components/Door/Open", "Equals": true}"#,
    )
}

/// A scenario with these steps, written as the elements of a JSON array.
fn scenario(steps: &str, goal: Json) -> Json {
    json_object! {
        "SchemaVersion": 1, "Title": "a test", "Steps": parse(&format!("[{steps}]")), "Goal": vec![goal],
    }
}

#[test]
fn the_third_person_scenario_hops_onto_the_higher_block() {
    let report = run(&mut third_person(), JUMP_BLOCKS).unwrap();
    assert_passed(&report);
    assert_eq!(report["Scenario"].as_str(), Some(JUMP_BLOCKS));
    let steps = report["Steps"].elements();
    assert_eq!(steps.len(), 4);
    assert!(steps.iter().all(|step| step["Ok"].as_bool() == Some(true)));
    assert_eq!(steps[2]["Do"].as_str(), Some("MoveTo"));
    assert_eq!(report["Goal"].elements()[0]["Actual"].as_bool(), Some(true));
    assert!(number(&report["SimSec"]) > 1.0);
    let budget = &report["FrameBudget"];
    for key in ["TargetFrameMs", "TickBudgetMs", "AverageTickMs"] {
        assert!(number(&budget[key]) > 0.0, "{key}");
    }
    assert!(report["Performance"].contains("SlowestRecentFrame"));
}

#[test]
fn the_first_person_scenario_knocks_the_crates() {
    let mut engine = TestEngine::playing(Box::new(FirstPersonSample), |_| {});
    let report = run(&mut engine, "game://playtests/knock_crates.playtest.json").unwrap();
    assert_passed(&report);
    assert_eq!(report["Goal"].elements().len(), 2);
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
    let twice = engine.call("playtest_run", json_object! { "Path": path, "Runs": 2 });
    let report = twice.unwrap();
    assert_passed(&report);
    let soak = &report["Soak"];
    assert_eq!(soak["RunsPassed"].as_u64(), Some(2));
    assert_eq!(soak["EntityCountStable"].as_bool(), Some(true));
}

#[test]
fn a_missed_goal_names_no_step() {
    let scenario = scenario(r#"{"Do": "Step", "DurationSec": 0.2}"#, crouched(true));
    let report = run_written(&mut third_person(), &scenario).unwrap();
    assert_eq!(report["Passed"].as_bool(), Some(false));
    assert_eq!(
        report["Goal"].elements()[0]["Actual"].as_bool(),
        Some(false)
    );
    assert_eq!(report["Steps"].elements()[0]["Ok"].as_bool(), Some(true));
    assert!(!report["Failure"].contains("Step"));
}

#[test]
fn fail_if_ends_the_run_at_the_step_where_it_turns_true() {
    let steps = r#"{"Do": "Step", "DurationSec": 0.2}, {"Do": "Step", "DurationSec": 0.2}"#;
    let mut scenario = scenario(steps, crouched(false));
    scenario.set("FailIf", vec![crouched(false)]);
    let report = run_written(&mut third_person(), &scenario).unwrap();
    assert_eq!(report["Passed"].as_bool(), Some(false));
    assert_eq!(report["Failure"]["Step"].as_u64(), Some(0));
    assert!(reason(&report).starts_with("FailIf[0] is true"));
    assert_eq!(report["Steps"].elements().len(), 1);
}

#[test]
fn a_malformed_scenario_is_refused_before_anything_runs() {
    let mut engine = third_person();
    let frames = engine.commands.runtime().stats().frames;
    let step = r#"{"Do": "Step", "DurationSec": 0.1}"#;
    let mut two_compares = crouched(true);
    two_compares.set("NotEquals", false);
    let mut no_slash = crouched(true);
    no_slash.set("Path", "Entities/0");
    let mut no_goal = scenario(step, crouched(true));
    no_goal.set("Goal", Json::array());
    let cases = [
        (
            scenario(
                r#"{"Do": "Step", "DurationSec": 0.1, "Secs": 1}"#,
                crouched(true),
            ),
            "Secs",
        ),
        (scenario(r#"{"Do": "Jump"}"#, crouched(true)), "Jump"),
        (scenario(step, two_compares), "exactly one of"),
        (scenario(step, no_slash), "JSON Pointer"),
        (
            scenario(r#"{"Do": "Call", "Tool": "playtest_run"}"#, crouched(true)),
            "another scenario",
        ),
        (scenario(r#"{"Do": "MoveTo"}"#, crouched(true)), "Position"),
        (no_goal, "Goal"),
    ];
    for (case, problem) in cases {
        let error = run_written(&mut engine, &case).unwrap_err();
        assert!(error.message.contains(problem), "{problem}: {error}");
    }
    assert!(run(&mut engine, "game://scenes/third_person_sample.scene.json").is_err());
    let no_runs = json_object! { "Path": JUMP_BLOCKS, "Runs": 0 };
    assert!(engine.call("playtest_run", no_runs).is_err());
    assert_eq!(engine.commands.runtime().stats().frames, frames);
}

#[test]
fn a_check_reads_with_a_query_tool_only() {
    let mut engine = third_person();
    let frames = engine.commands.runtime().stats().frames;
    let step = r#"{"Do": "Step", "DurationSec": 0.1}"#;
    for tool in ["playtest_run", "sim_step", "entity_patch", "no_such_tool"] {
        let named = json_object! { "Tool": tool, "Path": "/FramesExecuted", "AtLeast": 0 };
        let text = named.to_compact_text();
        let mut fail_if = scenario(step, crouched(false));
        fail_if.set("FailIf", vec![named.clone()]);
        let cases = [
            scenario(step, named),
            fail_if,
            scenario(
                &format!(r#"{{"Do": "Check", "Check": {text}}}"#),
                crouched(false),
            ),
            scenario(
                &format!(r#"{{"Do": "WaitUntil", "Check": {text}}}"#),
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
    let is_playing = game_state("Equals", "Playing").to_compact_text();
    format!(
        r#"{{"Do": "Step", "DurationSec": 0.1, "PressRepeatedly": ["interact"]}},
        {{"Do": "Check", "Check": {is_playing}}},
        {{"Do": "MoveTo", "Position": [-2.0, 0.0, -2.2], "Input": {{"Keys": ["KeyW"]}}}},
        {{"Do": "Step", "DurationSec": 0.3}},
        {{"Do": "LookAt", "Position": {point}}},
        {{"Do": "Step", "DurationSec": 1.0, "Input": {{"Actions": ["interact"]}}}},
        {{"Do": "Check", "Check": {}}}"#,
        store_door_open().to_compact_text()
    )
}

#[test]
fn interacting_opens_the_door_that_the_player_looks_at() {
    let mut engine = showcase("interaction");
    let caught = json_object! { "Next": "Caught" };
    let world = &mut engine.commands.runtime_mut().world;
    world
        .send_request_json("GameStateChangeRequest", &caught)
        .unwrap();
    engine.commands.step_frame().unwrap();

    let steps = format!(
        r#"{{"Do": "Step", "DurationSec": 0.1}}, {},
        {{"Do": "LookAt", "Entity": "StoreDoor"}},
        {{"Do": "Call", "Tool": "engine_state", "Params": {{"Part": "game"}}}}"#,
        use_what_is_at("[-2.0, 1.1, -3.5]")
    );
    let mut scenario = scenario(&steps, store_door_open());
    let doors = r#"{"Tool": "world_query", "Params": {"WithComponents": ["Door"]}, "Path": "/Entities", "AtLeast": 2}"#;
    scenario.set("Goal", vec![store_door_open(), parse(doors)]);
    scenario.set("Scene", "game://scenes/interaction.scene.json");
    scenario.set("FailIf", vec![game_state("Equals", "Caught")]);
    assert_passed(&run_written(&mut engine, &scenario).unwrap());
}

#[test]
fn interacting_while_looking_away_leaves_the_door_shut() {
    let scenario = scenario(&use_what_is_at("[-2.0, 3.0, 20.0]"), store_door_open());
    let report = run_written(&mut showcase("interaction"), &scenario).unwrap();
    assert_eq!(report["Failure"]["Step"].as_u64(), Some(6));
    let expected = "world_query /Entities/0/Components/Door/Open is false, wanted Equals true";
    assert_eq!(reason(&report), expected);
    assert_eq!(
        report["Goal"].elements()[0]["Actual"].as_bool(),
        Some(false)
    );
}

#[test]
fn a_failed_check_says_the_value_and_a_failed_move_the_distance() {
    let mut engine = showcase("interaction");
    let is_not_playing = game_state("NotEquals", "Playing").to_compact_text();
    let check = format!(r#"{{"Do": "Check", "Check": {is_not_playing}}}"#);
    let report = run_written(
        &mut engine,
        &scenario(&check, game_state("Equals", "Playing")),
    )
    .unwrap();
    let expected = r#"engine_state /GameState is "Playing", wanted NotEquals "Playing""#;
    assert_eq!(reason(&report), expected);

    let step =
        r#"{"Do": "MoveTo", "Entity": "StoreDoor", "Input": {"Keys": ["KeyW"]}, "MaxSec": 0.3}"#;
    let report = run_written(
        &mut engine,
        &scenario(step, game_state("Equals", "Playing")),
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
        r#"{{"Do": "Step", "DurationSec": 0.5}},
        {{"Do": "MoveTo", "Position": [0.0, 0.0, -3.5], "Input": {{"MoveAxis": [0.0, 1.0]}}, "MaxSec": {max_sec}}}"#
    );
    let report = run_written(&mut engine, &scenario(&steps, crouched(false))).unwrap();
    let moved_sec = number(&report["Steps"].elements()[1]["SimSec"]);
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
            r#"{{"Do": "WaitUntil", "MaxSec": 0.05, "Check": {{"Tool": "engine_state", "Params": {{"Part": "runtime"}},
            "Path": "/Stats/FramesExecuted", "AtLeast": {wanted}}}}}"#
        );
        let report = run_written(&mut engine, &scenario(&step, crouched(false))).unwrap();
        assert_eq!(report["Passed"].as_bool(), Some(is_in_time));
        assert_eq!(report["Frames"].as_u64(), Some(ALLOWED_FRAMES));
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
            let scenario = scenario(r#"{"Do": "Step", "DurationSec": 1.0}"#, crouched(false));
            let report = run_written(&mut engine, &scenario).unwrap();
            let ticks = engine.commands.runtime().tick() - before;
            assert_eq!(
                ticks, 60,
                "{frames_per_sec} frames per second, paused {paused}"
            );
            assert!((number(&report["SimSec"]) - 1.0).abs() < 1e-6);
        }
    }
}

#[test]
fn a_path_that_names_nothing_is_an_error_and_not_null() {
    let mut engine = third_person();
    let typo = "/Entities/0/Components/CharacterMovementRuntime/UsingCrouchShap";
    for compare in [r#""NotEquals": true"#, r#""Equals": null"#] {
        let step = format!(
            r#"{{"Do": "Check", "Check": {{"Tool": "world_query", "Params": {{"Name": "PlayerMannequin"}}, "Path": "{typo}", {compare}}}}}"#
        );
        let report = run_written(&mut engine, &scenario(&step, crouched(false))).unwrap();
        let expected = format!("world_query {typo}: the path names nothing in the result");
        assert_eq!(reason(&report), expected);
    }
    let step = r#"{"Do": "Check", "Check": {"Tool": "engine_state", "Params": {"Part": "game"}, "Path": "/GameState", "Equals": null}}"#;
    assert_passed(&run_written(&mut engine, &scenario(step, crouched(false))).unwrap());
}

#[test]
fn a_soak_starts_every_run_with_the_scene_anew() {
    let mut engine = third_person();
    let params = json_object! { "Path": JUMP_BLOCKS, "Runs": 3 };
    let report = engine.call("playtest_run", params).unwrap();
    assert_passed(&report);
    let soak = &report["Soak"];
    for count in ["RunsRequested", "RunsCompleted", "RunsPassed"] {
        assert_eq!(soak[count].as_u64(), Some(3), "{count}");
    }
    assert_eq!(soak["EntityCountStable"].as_bool(), Some(true));
    let runs = soak["Runs"].elements();
    assert_eq!(runs.len(), 3);
    for run in runs {
        assert_eq!(run["Frames"], runs[0]["Frames"]);
        assert_eq!(run["AliveEntities"], runs[0]["AliveEntities"]);
    }
}

#[test]
fn a_soak_needs_a_scene_to_start_again() {
    let mut engine = TestEngine::new();
    let check = json_object! { "Tool": "engine_state", "Path": "", "NotEquals": Json::Null };
    let written = scenario(r#"{"Do": "Step", "DurationSec": 0.1}"#, check);
    let path = "capture/soak.playtest.json";
    let files = engine.commands.runtime().files();
    files.write(path, &written.to_canonical_text()).unwrap();
    let params = json_object! { "Path": path, "Runs": 2 };
    let error = engine.call("playtest_run", params).unwrap_err();
    assert!(error.message.contains("needs a loaded scene"), "{error}");
}
