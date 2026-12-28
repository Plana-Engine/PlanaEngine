//! What an import decides before the cooker runs. The cooker's own tests import real files.

use std::path::{Path, PathBuf};

use plana_agent::asset_import::{ImportKind, default_target, explain_refused};
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

#[test]
fn the_extension_says_what_a_file_is_and_where_it_goes() {
    let kinds = [
        (".GLB", Some(ImportKind::Model)),
        (".vrm", Some(ImportKind::Model)),
        (".FBX", Some(ImportKind::Model)),
        (".Jpeg", Some(ImportKind::Image)),
        (".hdr", Some(ImportKind::Image)),
        (".flac", Some(ImportKind::Sound)),
        (".mp4", Some(ImportKind::Video)),
        (".blend", None),
        (".ogg", None),
        ("", None),
    ];
    for (extension, kind) in kinds {
        assert_eq!(ImportKind::of_extension(extension), kind, "{extension}");
    }
    assert!(explain_refused(".blend").contains(".glb"));
    assert!(explain_refused(".ogg").contains("WAV"));

    let targets = [
        ("/a/Noon.hdr", ImportKind::Image, "game://skies/noon"),
        ("/a/Lamp.ies", ImportKind::Image, "game://lights/lamp"),
        ("/a/Intro.mp4", ImportKind::Video, "game://videos/intro"),
        (
            "/me/My Rock (v2).GLB",
            ImportKind::Model,
            "game://models/my_rock_v2",
        ),
        (
            "C:/art/Grass.png",
            ImportKind::Image,
            "game://materials/grass",
        ),
        ("/tmp/__.wav", ImportKind::Sound, "game://audio/imported"),
    ];
    for (source, kind, target) in targets {
        assert_eq!(default_target(Path::new(source), kind), target);
    }
}

fn start() -> TestEngine {
    TestEngine::with(|config| {
        let game = config
            .files
            .capture_folder
            .as_ref()
            .unwrap()
            .with_file_name("game");
        std::fs::create_dir_all(&game).unwrap();
        config.files.game_content_root = Some(game);
    })
}

impl TestEngine {
    fn write_source(&self, name: &str, text: &str) -> PathBuf {
        let file = self.folder.path().join(name);
        std::fs::write(&file, text).unwrap();
        file
    }
    fn import(&mut self, source: &Path, target: &str) -> Result<Json> {
        let source = source.to_str().unwrap();
        self.call(
            "asset_import",
            json_object! { "source_path": source, "target": target },
        )
    }
    fn refusal(&mut self, source: &Path, target: &str) -> Error {
        self.import(source, target).unwrap_err()
    }
}

#[test]
fn what_cannot_be_taken_is_refused_and_nothing_is_written() {
    let mut engine = start();
    let ogg = engine.write_source("music.ogg", "OggS");
    let blend = engine.write_source("tree.blend", "BLENDER");
    let sound = engine.write_source("Blip Sound.wav", "RIFF");
    assert!(engine.refusal(&ogg, "").message.contains("WAV"));
    assert!(engine.refusal(&blend, "").message.contains(".glb"));
    for target in [
        "engine://audio/blip",
        "game://models/blip",
        "game://audio/",
        "game://audio/Blip",
        "game://audio//blip",
        "game://audio/../blip",
        "game://local/blip",
    ] {
        let refused = engine.refusal(&sound, target);
        assert!(refused.message.contains("target"), "{target}: {refused}");
    }
    let relative = engine.refusal(Path::new("relative.wav"), "");
    assert!(relative.message.contains("absolute"), "{relative}");
    let game = engine.folder.path().join("game");
    assert_eq!(std::fs::read_dir(game).unwrap().count(), 0);
}

#[test]
fn a_gltf_needs_every_file_that_it_names_beside_or_below_it() {
    let mut engine = start();
    let door = r#"{"asset":{"version":"2.0"},"buffers":[{"uri":"door.bin","byteLength":4}],
        "images":[{"uri":"wood.png"}]}"#;
    let door = engine.write_source("door.gltf", door);
    let message = engine.refusal(&door, "").message;
    assert!(
        message.contains("door.bin") && message.contains("wood.png"),
        "{message}"
    );

    let escaping =
        r#"{"asset":{"version":"2.0"},"buffers":[{"uri":"../secret.bin","byteLength":4}]}"#;
    let escaping = engine.write_source("escape.gltf", escaping);
    let message = engine.refusal(&escaping, "").message;
    assert!(message.contains("outside its own folder"), "{message}");
}

#[test]
fn an_engine_without_a_game_imports_nothing() {
    let mut engine = TestEngine::new();
    let sound = engine.write_source("blip.wav", "RIFF");
    let refused = engine.refusal(&sound, "");
    assert!(
        refused.message.contains("no game content is open"),
        "{refused}"
    );
}
