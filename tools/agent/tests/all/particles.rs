//! A particle effect that agents open, change and save. What the runtime does with the changes is tested there.

use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

const SPARKS: &str = "game://particles/sparks.particle.json";
const SPARKS_TEXT: &str = r#"{
    "SchemaVersion": 1,
    "Emitters": [
        {
            "Name": "sparks", "MaxParticles": 64, "Spawn": {"RatePerSec": 60.0},
            "Init": [
                {"Type": "Lifetime", "Sec": 0.5},
                {"Type": "ConeVelocity", "HalfAngleDeg": 20.0, "SpeedMps": 2.0},
                {"Type": "Size", "M": 0.2}
            ],
            "Render": {"Type": "Sprite", "BlendMode": "Additive", "EmissiveNits": 500.0}
        },
        {
            "Name": "smoke", "Spawn": {"RatePerSec": 10.0},
            "Init": [{"Type": "Lifetime", "Sec": 1.0}, {"Type": "Size", "M": 0.3}],
            "Render": {"Type": "Sprite"}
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
        sparks.run("scene_load", json_object! { "Path": SPARKS });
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
        let patch = json_object! { "Emitters": parse(emitters) };
        self.run("particle_patch", json_object! { "Patch": patch });
    }
    fn inspect(&mut self) -> Json {
        self.run("particle_inspect", Json::object())
    }
    fn effect(&mut self) -> Json {
        self.inspect()["Effect"].clone()
    }
    fn rate(&mut self) -> Option<f64> {
        let effect = self.effect();
        let sparks = &effect["Emitters"]["sparks"];
        sparks["Spawn"]["RatePerSec"].as_f64()
    }
    fn is_unsaved(&mut self) -> bool {
        self.inspect()["Unsaved"].as_bool().unwrap()
    }
    fn file(&self, path: &str) -> Json {
        self.0.commands.runtime().files().read_json(path).unwrap()
    }
}

#[test]
fn a_change_is_undone_redone_reset_and_saved() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks": {"Spawn": {"RatePerSec": 120.0}}}"#);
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
    let spawn = &saved["Emitters"].elements()[0]["Spawn"];
    assert_eq!(spawn["RatePerSec"].as_f64(), Some(120.0));
    let copy = "game://particles/copy.particle.json";
    sparks.run("particle_save", json_object! { "TargetPath": copy });
    assert_eq!(sparks.file(copy), saved);
}

#[test]
fn stopping_play_keeps_the_unsaved_changes() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks": {"Spawn": {"RatePerSec": 30.0}}}"#);
    sparks.run("sim_stop", Json::object());
    assert!(sparks.is_unsaved());
    assert_eq!(sparks.rate(), Some(30.0));
}

#[test]
fn taking_back_an_older_edit_keeps_the_newer_ones() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks": {"Spawn": {"RatePerSec": 120.0}, "Init": {"Size": {"M": 0.4}}}}"#);
    sparks.patch(r#"{"sparks": {"MaxParticles": 32, "Init": {"Rotation": {}}}}"#);
    sparks.patch(r#"{"embers": {}}"#);
    sparks.run("edit_revert", json_object! { "Step": 0 });
    let kept = sparks.effect();
    let changed = &kept["Emitters"]["sparks"];
    assert_eq!(changed["Spawn"]["RatePerSec"].as_f64(), Some(60.0));
    assert_eq!(changed["MaxParticles"].as_u64(), Some(32));
    assert!(changed["Init"].contains("Rotation"));
    assert_eq!(
        kept["EmitterOrder"],
        parse(r#"["sparks", "smoke", "embers"]"#)
    );
    sparks.run("edit_undo", Json::object());
    assert_eq!(sparks.rate(), Some(120.0));
}

#[test]
fn wrong_values_and_names_are_refused() {
    let mut sparks = Sparks::new();
    for (patch, problem) in [
        (r#"{"sparks": {"MaxParticles": 0}}"#, "MaxParticles"),
        (r#"{"fog": null}"#, "fog"),
        (r#"{"X": {"CopyOf": "fog"}}"#, "fog"),
        (r#"{"smoke": {"Name": "sparks"}}"#, "Name"),
    ] {
        let refusal = sparks.refusal(
            "particle_patch",
            &format!(r#"{{"Patch": {{"Emitters": {patch}}}}}"#),
        );
        assert!(refusal.contains(problem), "{refusal}");
    }
    assert!(!sparks.is_unsaved());
    let refusal = sparks.refusal("entity_spawn", r#"{"Name": "Extra"}"#);
    assert!(refusal.contains("particle_patch"), "{refusal}");
}

#[test]
fn emitters_and_modules_are_added_changed_and_removed_by_name() {
    let mut sparks = Sparks::new();
    sparks.patch(
        r#"{"smoke": null, "embers": {},
            "sparks": {"Init": {"Size": null}, "Update": {"Drag": {}, "Dissolve": {}}}}"#,
    );
    let effect = sparks.effect();
    assert_eq!(effect["EmitterOrder"], parse(r#"["sparks", "embers"]"#));
    let changed = &effect["Emitters"]["sparks"];
    assert!(!changed["Init"].contains("Size"));
    assert_eq!(changed["Update"]["Drag"]["PerSec"].as_f64(), Some(1.0));
    assert!(effect["Emitters"]["embers"]["Init"].contains("Lifetime"));

    // A renderer keeps what it can have.
    sparks.patch(r#"{"sparks": {"Render": {"Type": "Ribbon"}}}"#);
    let effect = sparks.effect();
    let ribbon = &effect["Emitters"]["sparks"];
    assert_eq!(ribbon["Render"]["EmissiveNits"].as_f64(), Some(500.0));
    assert!(ribbon["Update"].contains("Drag"));
    assert!(!ribbon["Update"].contains("Dissolve"));
}

#[test]
fn every_module_and_option_can_be_added_with_its_starting_values() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"embers": {}}"#);
    let answer = sparks.run("particle_inspect", json_object! { "IncludeSchema": true });
    let schema = &answer["Schema"];
    for list in ["Init", "Update"] {
        for module in schema[list].members().keys() {
            sparks.patch(&format!(
                r#"{{"embers": {{"{list}": {{"{module}": {{}}}}}}}}"#
            ));
        }
    }
    for option in schema["RenderOptions"].members().keys() {
        sparks.patch(&format!(
            r#"{{"embers": {{"Render": {{"{option}": {{}}}}}}}}"#
        ));
    }
    let effect = sparks.effect();
    let updates = effect["Emitters"]["embers"]["Update"].members().len();
    assert_eq!(updates, schema["Update"].members().len());
}

#[test]
fn an_emitter_is_renamed_and_copied_and_a_new_one_glows_like_its_effect() {
    let mut sparks = Sparks::new();
    sparks.patch(r#"{"sparks_2": {"CopyOf": "sparks"}, "smoke": {"Name": "fumes"}, "dust": {}}"#);
    let effect = sparks.effect();
    let order = parse(r#"["sparks", "fumes", "dust", "sparks_2"]"#);
    assert_eq!(effect["EmitterOrder"], order);
    let emitters = &effect["Emitters"];
    assert_eq!(emitters["sparks_2"], emitters["sparks"]);
    let glow = &emitters["dust"]["Render"]["EmissiveNits"];
    assert!(glow.as_f64() > Some(0.0));
    sparks.run("edit_undo", Json::object());
    assert_eq!(
        &sparks.effect()["EmitterOrder"],
        &parse(r#"["sparks", "smoke"]"#)
    );
}

#[test]
fn a_new_effect_starts_as_a_copy_and_is_written_once() {
    let mut sparks = Sparks::closed();
    let fresh = r#"{"Path": "game://particles/fresh.particle.json",
                    "CopyOf": "game://particles/sparks.particle.json"}"#;
    sparks.run("particle_create", parse(fresh));
    assert!(
        sparks
            .refusal("particle_create", fresh)
            .contains("already exists")
    );
    let wrong_name = r#"{"Path": "game://particles/fresh.json",
                         "CopyOf": "game://particles/sparks.particle.json"}"#;
    assert!(
        sparks
            .refusal("particle_create", wrong_name)
            .contains(".particle.json")
    );
    let no_source = r#"{"Path": "game://particles/new.particle.json", "CopyOf": "sparks"}"#;
    let refusal = sparks.refusal("particle_create", no_source);
    assert!(refusal.contains(SPARKS), "{refusal}");
    let bare = r#"{"Path": "game://particles/new.particle.json"}"#;
    let refusal = sparks.refusal("particle_create", bare);
    assert!(refusal.contains("CopyOf"), "{refusal}");

    let path = "game://particles/fresh.particle.json";
    sparks.run("scene_load", json_object! { "Path": path });
    let order = parse(r#"["sparks", "smoke"]"#);
    assert_eq!(sparks.effect()["EmitterOrder"], order);
}

#[test]
fn chosen_emitters_play_alone_without_a_change_to_the_effect() {
    let mut sparks = Sparks::new();
    sparks.run("particle_play", parse(r#"{"OnlyEmitters": ["smoke"]}"#));
    let seen = sparks.inspect();
    assert_eq!(seen["HiddenEmitters"], parse(r#"["sparks"]"#));
    assert_eq!(seen["Unsaved"].as_bool(), Some(false));
    assert_eq!(seen["Effect"]["Emitters"].members().len(), 2);
    assert!(
        sparks
            .refusal("particle_play", r#"{"OnlyEmitters": ["fog"]}"#)
            .contains("fog")
    );
    sparks.run("particle_play", Json::object());
    assert!(sparks.inspect()["HiddenEmitters"].is_empty());
}
