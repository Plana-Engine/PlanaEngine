//! A particle effect that agents open, change and save. What the runtime does with the changes is tested there.

use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

const SPARKS: &str = "game://particles/sparks.particle.json";
const SPARKS_TEXT: &str = r#"{
    "schema_version": 1,
    "emitters": [
        {
            "name": "sparks", "max_particles": 64, "spawn": {"rate_per_sec": 60.0},
            "init": [
                {"type": "Lifetime", "sec": 0.5},
                {"type": "ConeVelocity", "half_angle_deg": 20.0, "speed_mps": 2.0},
                {"type": "Size", "m": 0.2}
            ],
            "render": {"type": "Sprite", "blend_mode": "Additive", "emissive_nits": 500.0}
        },
        {
            "name": "smoke", "spawn": {"rate_per_sec": 10.0},
            "init": [{"type": "Lifetime", "sec": 1.0}, {"type": "Size", "m": 0.3}],
            "render": {"type": "Sprite"}
        }
    ]
}"#;

fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).expect("the test writes right JSON")
}

struct Sparks(TestEngine);

impl Sparks {
    fn new() -> Self {
        let mut sparks = Self::closed();
        sparks.run("scene_load", json_object! { "path": SPARKS });
        sparks
    }
    fn closed() -> Self {
        Self(TestEngine::with(|config| {
            let game = config
                .files
                .capture_folder
                .as_ref()
                .unwrap()
                .with_file_name("game");
            std::fs::create_dir_all(game.join("particles")).unwrap();
            std::fs::write(game.join("particles/sparks.particle.json"), SPARKS_TEXT).unwrap();
            config.files.game_content_root = Some(game);
        }))
    }

    #[track_caller]
    fn run(&mut self, command: &str, params: Json) -> Json {
        self.0.call(command, params).unwrap()
    }
    #[track_caller]
    fn refusal(&mut self, command: &str, params: &str) -> String {
        self.0.call(command, parse(params)).unwrap_err().message
    }
    #[track_caller]
    fn patch(&mut self, emitters: &str) {
        let patch = json_object! { "emitters": parse(emitters) };
        self.run("particle_patch", json_object! { "patch": patch });
    }
    fn inspect(&mut self) -> Json {
        self.run("particle_inspect", Json::object())
    }
    fn effect(&mut self) -> Json {
        self.inspect()["effect"].clone()
    }
    fn rate(&mut self) -> Option<f64> {
        let effect = self.effect();
        let sparks = &effect["emitters"]["sparks"];
        sparks["spawn"]["rate_per_sec"].as_f64()
    }
    fn is_unsaved(&mut self) -> bool {
        self.inspect()["unsaved"].as_bool().unwrap()
    }
    fn file(&self, path: &str) -> Json {
        self.0.commands.runtime().files().read_json(path).unwrap()
    }
}

#[test]
fn a_change_is_undone_redone_reset_and_saved() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks": {"spawn": {"rate_per_sec": 120.0}}}"#);
    assert_eq!(sparks.rate(), Some(120.0));
    assert!(sparks.is_unsaved());
    assert_eq!(sparks.file(SPARKS), parse(SPARKS_TEXT));

    sparks.run("edit_undo", Json::object());
    assert_eq!(sparks.rate(), Some(60.0));
    assert!(!sparks.is_unsaved());
    sparks.run("edit_redo", Json::object());
    assert_eq!(sparks.rate(), Some(120.0));

    sparks.run("particle_reset", Json::object());
    assert_eq!(sparks.rate(), Some(60.0));
    sparks.run("edit_undo", Json::object());
    assert_eq!(sparks.rate(), Some(120.0));

    sparks.run("scene_save", Json::object());
    assert!(!sparks.is_unsaved());
    let saved = sparks.file(SPARKS);
    let spawn = &saved["emitters"].elements()[0]["spawn"];
    assert_eq!(spawn["rate_per_sec"].as_f64(), Some(120.0));
    let copy = "game://particles/copy.particle.json";
    sparks.run("particle_save", json_object! { "target_path": copy });
    assert_eq!(sparks.file(copy), saved);
}

#[test]
fn stopping_play_keeps_the_unsaved_changes() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks": {"spawn": {"rate_per_sec": 30.0}}}"#);
    sparks.run("sim_stop", Json::object());
    assert!(sparks.is_unsaved());
    assert_eq!(sparks.rate(), Some(30.0));
}

#[test]
fn taking_back_an_older_edit_keeps_the_newer_ones() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks": {"spawn": {"rate_per_sec": 120.0}, "init": {"Size": {"m": 0.4}}}}"#);
    sparks.patch(r#"{"sparks": {"max_particles": 32, "init": {"Rotation": {}}}}"#);
    sparks.patch(r#"{"embers": {}}"#);
    sparks.run("edit_revert", json_object! { "step": 0 });
    let kept = sparks.effect();
    let changed = &kept["emitters"]["sparks"];
    assert_eq!(changed["spawn"]["rate_per_sec"].as_f64(), Some(60.0));
    assert_eq!(changed["max_particles"].as_u64(), Some(32));
    assert!(changed["init"].contains("Rotation"));
    assert_eq!(
        kept["emitter_order"],
        parse(r#"["sparks", "smoke", "embers"]"#)
    );
    sparks.run("edit_undo", Json::object());
    assert_eq!(sparks.rate(), Some(120.0));
}

#[test]
fn wrong_values_and_names_are_refused() {
    let mut sparks = Sparks::new();
    for (patch, problem) in [
        (r#"{"sparks": {"max_particles": 0}}"#, "max_particles"),
        (r#"{"fog": null}"#, "fog"),
        (r#"{"x": {"copy_of": "fog"}}"#, "fog"),
        (r#"{"smoke": {"name": "sparks"}}"#, "name"),
    ] {
        let refusal = sparks.refusal(
            "particle_patch",
            &format!(r#"{{"patch": {{"emitters": {patch}}}}}"#),
        );
        assert!(refusal.contains(problem), "{refusal}");
    }
    assert!(!sparks.is_unsaved());
    let refusal = sparks.refusal("entity_spawn", r#"{"name": "Extra"}"#);
    assert!(refusal.contains("particle_patch"), "{refusal}");
}

#[test]
fn emitters_and_modules_are_added_changed_and_removed_by_name() {
    let mut sparks = Sparks::new();
    sparks.patch(
        r#"{"smoke": null, "embers": {},
            "sparks": {"init": {"Size": null}, "update": {"Drag": {}, "Dissolve": {}}}}"#,
    );
    let effect = sparks.effect();
    assert_eq!(effect["emitter_order"], parse(r#"["sparks", "embers"]"#));
    let changed = &effect["emitters"]["sparks"];
    assert!(!changed["init"].contains("Size"));
    assert_eq!(changed["update"]["Drag"]["per_sec"].as_f64(), Some(1.0));
    assert!(effect["emitters"]["embers"]["init"].contains("Lifetime"));

    // A renderer keeps what it can have.
    sparks.patch(r#"{"sparks": {"render": {"type": "Ribbon"}}}"#);
    let effect = sparks.effect();
    let ribbon = &effect["emitters"]["sparks"];
    assert_eq!(ribbon["render"]["emissive_nits"].as_f64(), Some(500.0));
    assert!(ribbon["update"].contains("Drag"));
    assert!(!ribbon["update"].contains("Dissolve"));
}

#[test]
fn every_module_and_option_can_be_added_with_its_starting_values() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"embers": {}}"#);
    let answer = sparks.run("particle_inspect", json_object! { "include_schema": true });
    let schema = &answer["schema"];
    for list in ["init", "update"] {
        for module in schema[list].members().keys() {
            sparks.patch(&format!(
                r#"{{"embers": {{"{list}": {{"{module}": {{}}}}}}}}"#
            ));
        }
    }
    for option in schema["render_options"].members().keys() {
        sparks.patch(&format!(
            r#"{{"embers": {{"render": {{"{option}": {{}}}}}}}}"#
        ));
    }
    let effect = sparks.effect();
    let updates = effect["emitters"]["embers"]["update"].members().len();
    assert_eq!(updates, schema["update"].members().len());
}

#[test]
fn an_emitter_is_renamed_and_copied_and_a_new_one_glows_like_its_effect() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks_2": {"copy_of": "sparks"}, "smoke": {"name": "fumes"}, "dust": {}}"#);
    let effect = sparks.effect();
    let order = parse(r#"["sparks", "fumes", "dust", "sparks_2"]"#);
    assert_eq!(effect["emitter_order"], order);
    let emitters = &effect["emitters"];
    assert_eq!(emitters["sparks_2"], emitters["sparks"]);
    let glow = &emitters["dust"]["render"]["emissive_nits"];
    assert!(glow.as_f64() > Some(0.0));
    sparks.run("edit_undo", Json::object());
    assert_eq!(
        &sparks.effect()["emitter_order"],
        &parse(r#"["sparks", "smoke"]"#)
    );
}

#[test]
fn a_new_effect_starts_as_a_copy_and_is_written_once() {
    let mut sparks = Sparks::closed();
    let fresh = r#"{"path": "game://particles/fresh.particle.json",
                    "copy_of": "game://particles/sparks.particle.json"}"#;
    sparks.run("particle_create", parse(fresh));
    assert!(
        sparks
            .refusal("particle_create", fresh)
            .contains("already exists")
    );
    let wrong_name = r#"{"path": "game://particles/fresh.json",
                         "copy_of": "game://particles/sparks.particle.json"}"#;
    assert!(
        sparks
            .refusal("particle_create", wrong_name)
            .contains(".particle.json")
    );
    let no_source = r#"{"path": "game://particles/new.particle.json", "copy_of": "sparks"}"#;
    let refusal = sparks.refusal("particle_create", no_source);
    assert!(refusal.contains(SPARKS), "{refusal}");
    let bare = r#"{"path": "game://particles/new.particle.json"}"#;
    let refusal = sparks.refusal("particle_create", bare);
    assert!(refusal.contains("copy_of"), "{refusal}");

    let path = "game://particles/fresh.particle.json";
    sparks.run("scene_load", json_object! { "path": path });
    let order = parse(r#"["sparks", "smoke"]"#);
    assert_eq!(sparks.effect()["emitter_order"], order);
}

#[test]
fn chosen_emitters_play_alone_without_a_change_to_the_effect() {
    let mut sparks = Sparks::new();
    sparks.run("particle_play", parse(r#"{"only_emitters": ["smoke"]}"#));
    let seen = sparks.inspect();
    assert_eq!(seen["hidden_emitters"], parse(r#"["sparks"]"#));
    assert_eq!(seen["unsaved"].as_bool(), Some(false));
    assert_eq!(seen["effect"]["emitters"].members().len(), 2);
    assert!(
        sparks
            .refusal("particle_play", r#"{"only_emitters": ["fog"]}"#)
            .contains("fog")
    );
    sparks.run("particle_play", Json::object());
    assert!(sparks.inspect()["hidden_emitters"].is_empty());
}
