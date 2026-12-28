//! Which files of a content folder are cooked again after a change.

use std::collections::BTreeSet;
use std::fs::File;
use std::path::Path;
use std::sync::Mutex;
use std::time::{Duration, SystemTime};

use plana_cooker::app::{self, Options};
use plana_cooker::content::{ContentCook, ContentCookSummary, cook_content};
use plana_core::error::Result;

use crate::errors::Triangle;
use crate::fbx::CHARACTER;
use crate::{ContentFolder, assert_fails, content};

const TRIANGLE_FBX: &str = r#"; FBX 7.4.0 project file
FBXHeaderExtension:  {
    FBXVersion: 7400
}
Objects:  {
    Geometry: 10, "Geometry::Crate", "Mesh" {
        Vertices: *9 {
            a: 0,0,0,1,0,0,0,1,0
        }
        PolygonVertexIndex: *3 {
            a: 0,1,-3
        }
    }
    Model: 20, "Model::Crate", "Mesh" {
        Version: 232
    }
}
Connections:  {
    C: "OO",20,0
    C: "OO",10,20
}
"#;

fn tga(blue: u8) -> Vec<u8> {
    let mut image = vec![0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 24, 0];
    image.extend([blue, 0, 0]);
    image
}

struct Game {
    folder: ContentFolder,
    write_count: Mutex<u64>,
}

impl Game {
    fn new() -> Self {
        let game = Self {
            folder: ContentFolder::new(),
            write_count: Mutex::default(),
        };
        game.folder.write("plana_project.json", "{}");
        for name in ["chair", "table"] {
            let texture = format!(
                r#""textures": [{{"source": 0}}], "images": [{{"uri": "textures/{name}.tga"}}],
                "materials": [{{"name": "Paint", "pbrMetallicRoughness": {{"baseColorTexture": {{"index": 0}}}}}}],"#
            );
            let folder = format!("content/models/{name}");
            Triangle {
                primitives: r#"[{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]"#,
                more: &texture,
                ..Triangle::default()
            }
            .write(&game.folder, &folder);
            game.write(&format!("models/{name}/textures/{name}.tga"), tga(1));
        }
        for (file, text) in [
            (
                "models/chair/triangle.gltf.cook.json",
                r#"{"materials": [{"match": "*", "ramp": "../ramps/warm.tga"}]}"#,
            ),
            ("imported/crate.fbx", TRIANGLE_FBX),
            ("materials/base.material.json", r#"{"roughness": 0.5}"#),
            (
                "materials/middle.material.json",
                r#"{"parent": "base.material.json"}"#,
            ),
            (
                "materials/child.material.json",
                r#"{"parent": "middle.material.json"}"#,
            ),
            ("materials/other.material.json", r#"{"roughness": 0.25}"#),
        ] {
            game.write(file, text);
        }
        game.write("models/ramps/warm.tga", tga(2));
        game.write("imported/images/crate.tga", tga(3));
        game
    }

    /// Every write has a time of its own, however fast they follow each other.
    fn write(&self, file: &str, bytes: impl AsRef<[u8]>) {
        let path = self.folder.write(&format!("content/{file}"), bytes);
        let mut count = self.write_count.lock().unwrap();
        *count += 1;
        let time = SystemTime::now() + Duration::from_secs(*count);
        let file = File::options().write(true).open(path).unwrap();
        file.set_modified(time).unwrap();
    }

    fn try_cook(&self, compress_textures: bool) -> (BTreeSet<String>, Result<usize>) {
        let content = self.folder.path("content");
        let output = content.join("cooked");
        let cooked = Mutex::new(BTreeSet::new());
        let options = ContentCook {
            content: &content,
            key_start: "game://",
            output: &output,
            compress_textures,
            force: false,
            while_running: false,
        };
        let result = cook_content(&options, |file: &Path, key: &str| {
            let name = key.strip_prefix("game://").unwrap().to_owned();
            cooked.lock().unwrap().insert(name);
            let options = Options {
                output: Some(output.clone()),
                compress_textures,
                ..Options::default()
            };
            app::cook_file(&options, file, Some(key))
        });
        (
            cooked.into_inner().unwrap(),
            result.and_then(|summary| summary.check().map(|()| summary.cooked.len())),
        )
    }

    #[track_caller]
    fn assert_cooks(&self, files: &[&str]) {
        let (cooked, result) = self.try_cook(false);
        assert_eq!(result.unwrap(), files.len());
        assert_eq!(cooked, files.iter().map(|&file| file.to_owned()).collect());
    }

    fn assets(&self) -> Vec<String> {
        let manifest = self.folder.path("content/cooked/asset_manifest.json");
        let manifest = crate::read_json(&manifest);
        manifest["assets"].members().keys().cloned().collect()
    }
}

#[test]
fn a_change_cooks_exactly_what_reads_the_file() {
    let game = Game::new();
    let (all, result) = game.try_cook(false);
    assert_eq!((all.len(), result.unwrap()), (11, 11));
    game.assert_cooks(&[]);

    game.write("models/chair/textures/chair.tga", tga(9));
    game.assert_cooks(&[
        "models/chair/textures/chair.tga",
        "models/chair/triangle.gltf",
    ]);
    game.write("models/ramps/warm.tga", tga(9));
    game.assert_cooks(&["models/ramps/warm.tga", "models/chair/triangle.gltf"]);
    game.write("imported/images/crate.tga", tga(9));
    game.assert_cooks(&["imported/images/crate.tga", "imported/crate.fbx"]);
    game.write("materials/base.material.json", r#"{"roughness": 0.75}"#);
    game.assert_cooks(&[
        "materials/base.material.json",
        "materials/middle.material.json",
        "materials/child.material.json",
    ]);
    game.write("scenes/hall.scene.json", "{}");
    game.assert_cooks(&[]);
}

#[test]
fn an_image_outside_the_folder_of_an_fbx_that_names_it_cooks_the_fbx_again() {
    let game = Game::new();
    game.write("people/walk/fbx/walk.fbx", CHARACTER);
    let cloth = std::fs::read(content().join("particles/textures/leaf.png")).unwrap();
    game.write("people/art/cloth.png", &cloth);
    game.try_cook(false).1.unwrap();
    game.assert_cooks(&[]);
    game.write("people/art/cloth.png", cloth);
    game.assert_cooks(&["people/art/cloth.png", "people/walk/fbx/walk.fbx"]);
}

#[test]
fn a_new_file_that_a_cook_would_have_read_cooks_again() {
    let game = Game::new();
    game.try_cook(false).1.unwrap();
    game.write(
        "models/table/triangle.gltf.cook.json",
        r#"{"materials": [{"match": "*", "roughness": 0.1}]}"#,
    );
    game.assert_cooks(&["models/table/triangle.gltf"]);
    game.write("imported/late.tga", tga(4));
    game.assert_cooks(&["imported/late.tga", "imported/crate.fbx"]);
}

#[test]
fn assets_of_a_removed_source_leave_the_manifest() {
    let game = Game::new();
    game.try_cook(false).1.unwrap();
    let mut left = game.assets();
    let is_of_removed = |key: &String| {
        key == "game://materials/other.material.json"
            || key.starts_with("game://models/table/triangle.gltf")
    };
    assert!(left.iter().filter(|key| is_of_removed(key)).count() > 2);
    left.retain(|key| !is_of_removed(key));
    for file in [
        "materials/other.material.json",
        "models/table/triangle.gltf",
    ] {
        std::fs::remove_file(game.folder.path(&format!("content/{file}"))).unwrap();
    }
    game.assert_cooks(&[]);
    assert_eq!(game.assets(), left);

    // Another way to cook does not hide that a source is gone.
    std::fs::remove_file(game.folder.path("content/materials/child.material.json")).unwrap();
    assert_eq!(game.try_cook(true).1.unwrap(), 8);
    let child = "game://materials/child.material.json".to_owned();
    assert!(left.contains(&child) && !game.assets().contains(&child));
}

#[test]
fn a_cook_beside_a_running_engine_leaves_what_the_engine_may_use() {
    let game = Game::new();
    game.try_cook(true).1.unwrap();
    let assets = game.assets();
    let content = game.folder.path("content");
    let other = content.join("materials/other.material.json");
    std::fs::remove_file(&other).unwrap();
    game.write("materials/child.material.json", r#"{"roughness": 0.25}"#);

    let options = Options {
        content: Some(content.clone()),
        while_running: true,
        ..Options::default()
    };
    let cook = || {
        cook_content(
            &ContentCook {
                content: &content,
                key_start: "game://",
                output: &content.join("cooked"),
                compress_textures: false,
                force: false,
                while_running: true,
            },
            |file, key| app::cook_file(&options, file, Some(key)),
        )
        .unwrap()
    };
    // The others were cooked another way, which the next start puts right.
    let summary = cook();
    assert_eq!(summary.cooked, ["game://materials/child.material.json"]);
    assert_eq!(summary.deleted, ["game://materials/other.material.json"]);
    assert_eq!(cook().deleted, summary.deleted);
    assert_eq!(game.assets(), assets);

    assert_eq!(game.try_cook(false).1.unwrap(), 10);
    assert_eq!(game.assets().len(), assets.len() - 1);
}

#[test]
fn assets_cooked_on_their_own_stay_in_the_manifest() {
    let game = Game::new();
    let own = "game://local/rock.material.json";
    game.write("local/rock.material.json", r#"{"roughness": 0.5}"#);
    let output = game.folder.path("content/cooked");
    let options = Options {
        output: Some(output),
        ..Options::default()
    };
    let file = game.folder.path("content/local/rock.material.json");
    app::cook_file(&options, &file, Some(own)).unwrap();
    game.try_cook(false).1.unwrap();
    std::fs::remove_file(game.folder.path("content/materials/other.material.json")).unwrap();
    game.try_cook(false).1.unwrap();
    assert!(game.assets().contains(&own.to_owned()));
}

#[test]
fn a_folder_without_assets_gets_an_empty_manifest() {
    let folder = ContentFolder::new();
    folder.write("content/scenes/level.scene.json", "{}");
    let summary = cook_content(
        &ContentCook {
            content: &folder.path("content"),
            key_start: "game://",
            output: &folder.path("cooked"),
            compress_textures: false,
            force: false,
            while_running: false,
        },
        |_, _| panic!("nothing to cook"),
    )
    .unwrap();
    assert_eq!(summary, ContentCookSummary::default());
    assert!(folder.path("cooked/asset_manifest.json").is_file());
}

#[test]
fn a_failed_cook_is_reported_and_tried_again() {
    let game = Game::new();
    game.write("models/ramps/warm.tga", "no image");
    let (_, result) = game.try_cook(false);
    assert_fails(result, "2 of 11 files could not be cooked");
    let (tried, _) = game.try_cook(false);
    assert_eq!(tried.len(), 2);
    game.write("models/ramps/warm.tga", tga(2));
    game.assert_cooks(&["models/ramps/warm.tga", "models/chair/triangle.gltf"]);
}

#[test]
fn compressed_textures_cook_everything_again() {
    let game = Game::new();
    game.try_cook(false).1.unwrap();
    assert_eq!(game.try_cook(true).1.unwrap(), 11);
}
