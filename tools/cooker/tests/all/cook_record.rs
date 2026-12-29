//! What a cook of a content folder remembers of files that failed, were missing or changed meanwhile.

use std::fs::{self, File};
use std::path::Path;
use std::sync::Mutex;
use std::time::{Duration, SystemTime};

use plana_cooker::app::{self, Options};
use plana_cooker::content::{ContentCook, ContentCookSummary, cook_content};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_platform::disk::read_json_file;

use crate::fbx::CHARACTER;
use crate::{ContentFolder, content};

/// A game in game/ whose cooked files lie in cooked/, where `ContentFolder` looks for them.
struct Game {
    folder: ContentFolder,
    write_count: Mutex<u64>,
}

impl Game {
    fn new() -> Self {
        let folder = ContentFolder::new();
        folder.write("game/plana_project.json", "{}");
        Self {
            folder,
            write_count: Mutex::default(),
        }
    }

    /// Every write has a time of its own, however fast they follow each other.
    fn write(&self, file: &str, bytes: impl AsRef<[u8]>) {
        let path = self.folder.write(&format!("game/content/{file}"), bytes);
        let mut count = self.write_count.lock().unwrap();
        *count += 1;
        let time = SystemTime::now() + Duration::from_secs(*count);
        let file = File::options().write(true).open(path).unwrap();
        file.set_modified(time).unwrap();
    }

    fn cook_with(
        &self,
        force: bool,
        cook: impl Fn(&Path, &str) -> Result<Vec<String>> + Sync,
    ) -> ContentCookSummary {
        let options = ContentCook {
            content: &self.folder.path("game/content"),
            key_start: "game://",
            output: &self.folder.cooked(),
            compress_textures: false,
            force,
            while_running: false,
        };
        cook_content(&options, cook).unwrap()
    }

    fn cook_file(&self, file: &Path, key: &str) -> Result<Vec<String>> {
        let options = Options {
            output: Some(self.folder.cooked()),
            ..Options::default()
        };
        app::cook_file(&options, file, Some(key))
    }

    fn cook(&self) -> ContentCookSummary {
        self.cook_with(false, |file, key| self.cook_file(file, key))
    }
}

fn broken() -> Error {
    Error::new(ErrorCode::Internal, "broken")
}

#[test]
fn a_river_that_failed_is_tried_again() {
    const RIVER: &str = "game://rivers/brook.water.json";
    let game = Game::new();
    game.write("materials/bank.material.json", r#"{"roughness": 0.5}"#);
    game.write("rivers/brook.water.json", "{}");
    let all_work = game.cook_with(false, |_, _| Ok(Vec::new()));
    assert_eq!(all_work.cooked.len(), 2);
    assert_eq!(game.cook_with(false, |_, _| Ok(Vec::new())).unchanged, 2);

    game.write("materials/bank.material.json", r#"{"roughness": 0.25}"#);
    let river_fails = |_: &Path, key: &str| {
        if key == RIVER {
            Err(broken())
        } else {
            Ok(Vec::new())
        }
    };
    let first = game.cook_with(false, river_fails);
    assert!(first.failed.contains_key(RIVER));
    let second = game.cook_with(false, river_fails);
    assert!(
        second.failed.contains_key(RIVER),
        "the river is still broken, but the cook says {second:?}"
    );
}

#[test]
fn a_file_written_while_its_model_cooks_cooks_the_model_again() {
    const MODEL: &str = "game://models/crate.gltf";
    let game = Game::new();
    game.write("models/crate.gltf", "{}");
    game.write("models/crate.bin", "old");
    let companion = game.folder.path("game/content/models/crate.bin");
    let first = game.cook_with(false, |_, _| {
        // The cook read the old bytes; then the exporter wrote the new ones.
        assert_eq!(fs::read(&companion).unwrap(), b"old");
        game.write("models/crate.bin", "the new bytes");
        Ok(vec![companion.to_str().unwrap().to_owned()])
    });
    assert_eq!(first.cooked, [MODEL]);
    let second = game.cook_with(false, |_, _| Ok(Vec::new()));
    assert_eq!(second.cooked, [MODEL], "it holds the old bytes: {second:?}");
}

#[test]
fn a_deleted_source_takes_its_assets_along_though_its_last_cook_failed() {
    const KEY: &str = "game://materials/old.material.json";
    let game = Game::new();
    game.write("materials/old.material.json", r#"{"roughness": 0.5}"#);
    game.write("materials/other.material.json", r#"{"roughness": 0.5}"#);
    assert!(game.cook().failed.is_empty());
    let has_asset = || game.folder.manifest()["assets"].members().contains_key(KEY);
    assert!(has_asset());

    // As after an update of the cooker, which cooks everything again.
    let forced = game.cook_with(true, |file, key| {
        if key == KEY {
            Err(broken())
        } else {
            game.cook_file(file, key)
        }
    });
    assert!(forced.failed.contains_key(KEY));
    let source = "game/content/materials/old.material.json";
    fs::remove_file(game.folder.path(source)).unwrap();
    assert!(game.cook().failed.is_empty());
    assert!(!has_asset(), "nothing makes this asset any more");
}

#[test]
fn an_image_that_an_fbx_lacked_cooks_it_again_when_it_comes() {
    const MODEL: &str = "game://people/walk/fbx/walk.fbx";
    let game = Game::new();
    game.write("people/walk/fbx/walk.fbx", CHARACTER);
    let first = game.cook();
    assert_eq!(first.cooked, [MODEL], "{first:?}");
    // The FBX names ..\..\art\cloth.png.
    let cloth = fs::read(content().join("particles/textures/leaf.png")).unwrap();
    game.write("people/art/cloth.png", cloth);
    let second = game.cook();
    assert!(second.failed.is_empty(), "{second:?}");
    assert!(second.cooked.iter().any(|key| key == MODEL), "{second:?}");
}

#[test]
fn the_cooker_is_hashed_again_only_when_its_file_changed() {
    let game = Game::new();
    game.write("materials/bank.material.json", r#"{"roughness": 0.5}"#);
    game.cook();
    let record_file = game.folder.cooked().join("cooked_sources.json");
    let change_record = |change: &dyn Fn(&mut Json)| {
        let mut record = read_json_file(&record_file).unwrap();
        change(&mut record["cooker"]);
        fs::write(&record_file, record.to_compact_text()).unwrap();
    };

    change_record(&|cooker| cooker.set("program_hash", "of another build"));
    assert_eq!(game.cook().unchanged, 1);

    change_record(&|cooker| cooker["program"].set("size", 1));
    assert_eq!(game.cook().cooked.len(), 1);
    assert_eq!(game.cook().unchanged, 1);
}

#[test]
fn an_image_of_colors_in_a_normal_slot_is_refused_until_its_sidecar_says_what_it_holds() {
    const WALL: &str = "game://materials/wall.material.json";
    let game = Game::new();
    let mut tga = vec![0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 24, 0];
    tga.extend([255, 128, 128]);
    game.write("textures/bumps.tga", tga);
    game.write(
        "materials/wall.material.json",
        r#"{"normal_texture": "game://textures/bumps.tga"}"#,
    );
    let refused = &game.cook().failed[WALL];
    assert!(refused.contains("normal_texture"), "{refused}");
    assert!(refused.contains("bumps.tga.cook.json"), "{refused}");

    game.write(
        "textures/bumps.tga.cook.json",
        r#"{"unrelated_channels": true}"#,
    );
    let cooked = game.cook();
    assert!(cooked.failed.is_empty(), "{cooked:?}");
    assert!(cooked.cooked.iter().any(|key| key == WALL));

    fs::remove_file(
        game.folder
            .path("game/content/textures/bumps.tga.cook.json"),
    )
    .unwrap();
    assert!(game.cook().failed.contains_key(WALL));
}
