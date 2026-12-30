use std::collections::BTreeSet;
use std::fs;
use std::path::Path;

use plana_asset::format::MANIFEST_SCHEMA_VERSION;
use plana_cooker::level_files::find_level_files;
use plana_cooker::packager::{GamePackageOptions, GamePackageSummary, package_game};
use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::pak::{PACKAGE_DATA_FOLDER_NAME, PakIndex, read_pak_index};

use crate::{ContentFolder, assert_fails, run_cooker};

const LEVEL: &str = "samples/demo/content/scenes/level.scene.json";
const LEVEL_CRATE: &str = "samples/demo/content/scenes/level.scene/Crate.entity.json";
const DEMO_CODE: &str = "samples/demo/src/lib.rs";
/// The engine's own code names it, so every package has it.
const PARTICLE_DOT: &str = plana_core::engine_assets::DEFAULT_PARTICLE_TEXTURE;
const HERO_MESH: &str = "engine://models/hero/mesh_0";
const HERO_WALK: &str = "engine://models/hero/anim_Walk";
const DAWN: &str = "engine://skies/dawn";

fn write_all(folder: &ContentFolder, files: &[(&str, &str)]) {
    for (path, text) in files {
        folder.write(path, text);
    }
}

/// Writes the assets as cooked/asset<n>.passet with their manifest, and a cooked file of an older build. The text of an
/// asset names other assets like the metadata of a real cooked file.
fn write_cooked_assets(folder: &ContentFolder, content: &str, assets: &[(&str, &str)]) {
    let mut manifest = json_object! {
        "schema_version": MANIFEST_SCHEMA_VERSION, "assets": Json::object(), "models": Json::object(),
    };
    for (index, (key, cooked_text)) in assets.iter().enumerate() {
        let cooked_path = format!("cooked/asset{index}.passet");
        folder.write(&format!("{content}/{cooked_path}"), cooked_text);
        let entry = json_object! {"cooked_path": cooked_path, "kind": "Mesh"};
        manifest["assets"].set(key, entry);
        if let Some(model) = key.strip_suffix("/mesh_0") {
            let nodes = vec![json_object! {"mesh": *key}];
            manifest["models"].set(model, json_object! {"nodes": nodes});
        }
    }
    let manifest_path = format!("{content}/cooked/asset_manifest.json");
    folder.write(&manifest_path, manifest.to_compact_text());
    folder.write(&format!("{content}/cooked/older_build.passet"), "stale");
}

/// The checkout of the game "demo" with its shipping build in bin.
fn shipping_build() -> ContentFolder {
    let folder = ContentFolder::new();
    folder.write(&format!("bin/{}", demo_program()), "executable");
    write_all(
        &folder,
        &[
            ("bin/plana_cooker", "a tool, not part of the game"),
            ("bin/shaders/cooked/PbrLit.VsMain.vertex.spv", "spirv"),
            ("bin/shaders/AreaLightGgx.dds", "lut"),
            ("bin/licenses/glm.txt", "glm license\r\n"),
            ("engine/content/scenes/menu.scene.json", "{}"),
            (
                "engine/content/scenes/menu.scene/Door.entity.json",
                r#"{"prefab": "engine://prefabs/door.prefab.json"}"#,
            ),
            (
                "engine/content/models/kit/LICENSE.txt",
                "\u{FEFF}kit license",
            ),
            (
                "engine/content/audio/rain.wav",
                "a sound that the engine reads as it is",
            ),
            (
                "engine/content/models/kit/kit.gltf",
                "the source of cooked assets",
            ),
            (
                "engine/content/local/models/private.glb",
                "not redistributable",
            ),
            ("engine/content/editor/ui/shell.ui.json", "{}"),
            ("samples/demo/demo.plana", r#"{"name": "demo"}"#),
            (LEVEL, "{}"),
            (LEVEL_CRATE, "{}"),
            ("samples/demo/content/local/scenes/test.scene.json", "{}"),
            (DEMO_CODE, "fn demo() {}"),
        ],
    );
    write_cooked_assets(&folder, "bin/content", &[]);
    write_cooked_assets(&folder, "bin/samples/demo/content", &[]);
    folder
}

fn demo_program() -> String {
    format!("plana_demo{}", std::env::consts::EXE_SUFFIX)
}

fn package_as(folder: &ContentFolder, game: &str) -> Result<GamePackageSummary> {
    package_game(&GamePackageOptions {
        game: &folder.path(game),
        engine_content: &folder.path("engine/content"),
        build: &folder.path("bin"),
        output: &folder.path("package"),
    })
}

fn package(folder: &ContentFolder) -> Result<GamePackageSummary> {
    package_as(folder, "samples/demo")
}

fn run_package(folder: &ContentFolder, output: &str) -> u8 {
    let [game, content, bin, output] = ["samples/demo", "engine/content", "bin", output]
        .map(|name| folder.path(name).to_str().unwrap().to_owned());
    let args = [
        "--package",
        &game,
        "--engine-content",
        &content,
        "--input",
        &bin,
        "--output",
        &output,
    ];
    run_cooker(&args)
}

/// The content paths in a new package.
fn packed_files(folder: &ContentFolder) -> PakIndex {
    let old = folder.path("package");
    if old.exists() {
        fs::remove_dir_all(old).unwrap();
    }
    let packed = package(folder).unwrap();
    let files = read_pak_index(&packed.pak_path).unwrap();
    assert_eq!(packed.packed_file_count, files.len());
    assert!(!files.contains_key("engine://cooked/older_build.passet"));
    assert!(!files.contains_key("game://cooked/older_build.passet"));
    files
}

/// Which of the engine's cooked assets a new package holds.
fn packed_assets<'a>(folder: &ContentFolder, assets: &[(&'a str, &str)]) -> Vec<&'a str> {
    let files = packed_files(folder);
    let is_packed = |index| files.contains_key(&format!("engine://cooked/asset{index}.passet"));
    let mut packed = Vec::new();
    for (index, (key, _)) in assets.iter().enumerate() {
        if is_packed(index) {
            packed.push(*key);
        }
    }
    packed
}

fn names_in(folder: &Path) -> BTreeSet<String> {
    let entries = fs::read_dir(folder).unwrap();
    entries
        .map(|entry| entry.unwrap().file_name().into_string().unwrap())
        .collect()
}

#[test]
fn a_game_package_holds_the_executable_and_a_data_folder_with_one_pak_and_one_file_of_licenses() {
    let folder = shipping_build();
    let ways = "cooked/navigation/0123456789abcdef/-1_0.navmesh";
    folder.write(&format!("bin/samples/demo/content/{ways}"), "tiles");
    let files = packed_files(&folder);
    assert!(files.contains_key(&format!("game://{ways}")));
    assert_eq!(run_package(&folder, "cli_package"), 0);
    let cli_data = folder.path("cli_package").join(PACKAGE_DATA_FOLDER_NAME);
    assert!(cli_data.join("demo.pak").exists());

    let package_folder = folder.path("package");
    let data = package_folder.join(PACKAGE_DATA_FOLDER_NAME);
    let expected = [PACKAGE_DATA_FOLDER_NAME.to_owned(), demo_program()];
    assert_eq!(names_in(&package_folder), BTreeSet::from(expected));
    let expected = ["ThirdPartyNotices.txt", "demo.pak"].map(str::to_owned);
    assert_eq!(names_in(&data), BTreeSet::from(expected));
    let notices = fs::read_to_string(data.join("ThirdPartyNotices.txt")).unwrap();
    assert!(notices.contains("\n- engine://models/kit/LICENSE.txt\n- glm\n"));
    let rule = "=".repeat(80);
    let kit = format!("\n{rule}\nengine://models/kit/LICENSE.txt\n{rule}\n\nkit license\n");
    let glm = format!("\n{rule}\nglm\n{rule}\n\nglm license\n");
    assert!(notices.contains(&(kit + &glm)));

    for path in [
        "shader://cooked/PbrLit.VsMain.vertex.spv",
        "shader://AreaLightGgx.dds",
        "engine://scenes/menu.scene.json",
        "engine://scenes/menu.scene/Door.entity.json",
        "engine://audio/rain.wav",
        "engine://cooked/asset_manifest.json",
        "game://scenes/level.scene.json",
        "game://scenes/level.scene/Crate.entity.json",
        "game://cooked/asset_manifest.json",
    ] {
        assert!(files.contains_key(path), "{path} is missing");
    }
    for path in [
        "engine://local/models/private.glb",
        "engine://models/kit/kit.gltf",
        "game://local/scenes/test.scene.json",
        "engine://editor/ui/shell.ui.json",
    ] {
        assert!(!files.contains_key(path), "{path} is packed");
    }

    let over_the_old_one = package(&folder).err().unwrap();
    assert_eq!(over_the_old_one.code, ErrorCode::Refused);
}

#[test]
fn a_game_whose_content_names_files_the_package_lacks_is_refused() {
    for prefab in [
        "engine://local/prefabs/private.prefab.json",
        "engine://editor/prefabs/prefab_thumbnail/sun_and_sky.prefab.json",
    ] {
        let folder = shipping_build();
        folder.write(LEVEL_CRATE, format!(r#"{{"prefab": "{prefab}"}}"#));
        let file = "game://scenes/level.scene/Crate.entity.json";
        let error = assert_fails(package(&folder), file);
        assert_eq!(error.code, ErrorCode::Refused);
        assert_eq!(run_package(&folder, "package"), 1);
        assert!(!folder.path("package").exists());
    }
    let unknown = package_as(&shipping_build(), "samples/other")
        .err()
        .unwrap();
    assert_eq!(unknown.code, ErrorCode::NotFound);
}

#[test]
fn a_build_without_shaders_content_or_licenses_is_refused() {
    for missing in [
        "shaders/cooked",
        "content/cooked",
        "samples/demo/content/cooked",
        "licenses",
    ] {
        let folder = shipping_build();
        fs::remove_dir_all(folder.path("bin").join(missing)).unwrap();
        let error = assert_fails(package(&folder), missing);
        assert_eq!(error.code, ErrorCode::NotFound);
        assert!(!folder.path("package").exists());
    }
}

#[test]
fn a_package_holds_the_cooked_engine_assets_that_the_game_names_and_what_those_name() {
    let folder = shipping_build();
    let assets = [
        (PARTICLE_DOT, ""),
        (HERO_MESH, "\u{1} engine://models/hero/mat_0\u{2}"),
        (
            "engine://models/hero/mat_0",
            r#""engine://models/hero/tex_0""#,
        ),
        ("engine://models/hero/tex_0", ""),
        ("engine://models/hero/skeleton", ""),
        (HERO_WALK, ""),
        ("engine://models/hero/anim_WalkFast", ""),
        (
            "engine://models/unused/mesh_0",
            "engine://models/unused/mat_0",
        ),
        ("engine://models/unused/mat_0", ""),
        (DAWN, ""),
        ("engine://editor/models/gizmo.glb/mesh_0", ""),
    ];
    write_cooked_assets(&folder, "bin/content", &assets);
    assert_eq!(packed_assets(&folder, &assets), [PARTICLE_DOT]);
    let entry = packed_files(&folder)["engine://cooked/asset_manifest.json"];
    let pak = fs::read(folder.path("package/Data/demo.pak")).unwrap();
    let manifest = &pak[entry.offset_bytes as usize..][..entry.size_bytes as usize];
    let manifest = Json::parse(manifest).unwrap();
    assert!(manifest["assets"].members().keys().eq([PARTICLE_DOT]));

    // A placed model, its materials, textures and skeleton, but none of its clips.
    folder.write(LEVEL, r#"{"model": "engine://models/hero"}"#);
    let hero = assets[..5].iter().map(|(key, _)| *key);
    assert_eq!(packed_assets(&folder, &assets), hero.collect::<Vec<_>>());

    // An engine file that names a clip.
    folder.write(
        "engine/content/graphs/walk.animgraph.json",
        r#"{"clip": "engine://models/hero/anim_Walk"}"#,
    );
    folder.write(LEVEL, r#"{"graph": "engine://graphs/walk.animgraph.json"}"#);
    assert_eq!(packed_assets(&folder, &assets), [PARTICLE_DOT, HERO_WALK]);

    folder.write(LEVEL, "{}");
    folder.write(
        "engine/content/prefabs/day/dawn_sky.prefab.json",
        r#"{"sky": "engine://skies/dawn"}"#,
    );
    for (code, expected) in [
        (
            r#"play(AnimationClipPath::new("engine://models/hero/anim_Walk"));"#,
            HERO_WALK,
        ),
        (
            r#"spawn(PrefabPath::new("engine://prefabs/day/dawn_sky.prefab.json"));"#,
            DAWN,
        ),
    ] {
        folder.write(DEMO_CODE, code);
        assert_eq!(packed_assets(&folder, &assets), [PARTICLE_DOT, expected]);
    }
}

/// The engine finds the pieces by the name of the model or mesh, which does not name them.
#[test]
fn a_package_holds_the_pieces_of_what_breaks_and_their_dust() {
    let folder = shipping_build();
    folder.write(
        "engine/content/prefabs/dust.prefab.json",
        r#"{"texture": "engine://textures/dust.png"}"#,
    );
    let assets = [
        (PARTICLE_DOT, ""),
        (
            "engine://models/wall/fracture",
            "engine://models/wall/piece_0",
        ),
        ("engine://models/wall/mesh_0", ""),
        (
            "engine://models/wall/mesh_0/fracture",
            r#""engine://models/wall/piece_0" "engine://prefabs/dust.prefab.json""#,
        ),
        ("engine://models/wall/piece_0", ""),
        ("engine://textures/dust.png", ""),
    ];
    write_cooked_assets(&folder, "bin/content", &assets);
    let names = |indices: &[usize]| -> Vec<&str> { indices.iter().map(|&i| assets[i].0).collect() };
    folder.write(LEVEL, r#"{"mesh": "engine://models/wall/mesh_0"}"#);
    assert_eq!(packed_assets(&folder, &assets), names(&[0, 2, 3, 4, 5]));
    folder.write(LEVEL, r#"{"mesh": "engine://models/wall"}"#);
    assert_eq!(packed_assets(&folder, &assets), names(&[0, 1, 2, 3, 4, 5]));
}

#[test]
fn cooked_files_lie_in_a_package_in_the_order_of_the_assets_they_hold() {
    let folder = shipping_build();
    let assets = [
        ("game://models/tree/mesh_0", "tree"),
        ("game://models/gate/mesh_0", "gate"),
        ("game://models/rock/mesh_0", "rock"),
    ];
    write_cooked_assets(&folder, "bin/samples/demo/content", &assets);
    let mut files: Vec<_> = packed_files(&folder).into_iter().collect();
    files.sort_by_key(|(_, entry)| entry.offset_bytes);
    let paths = files.iter().map(|(path, _)| path.as_str());
    let of_the_models =
        paths.filter(|path| path.starts_with("game://cooked/asset") && path.ends_with(".passet"));
    let [gate, rock, tree] = [1, 2, 0].map(|index| format!("game://cooked/asset{index}.passet"));
    assert!(of_the_models.eq([&gate, &rock, &tree]));
}

#[test]
fn only_the_cooked_game_assets_of_now_say_which_engine_assets_a_game_uses() {
    let folder = shipping_build();
    let rust = "engine://materials/rust";
    let moss = "engine://materials/moss";
    let assets = [(PARTICLE_DOT, ""), (rust, ""), (moss, "")];
    write_cooked_assets(&folder, "bin/content", &assets);
    let game_content = "bin/samples/demo/content";
    let gate = (
        "game://models/gate/mesh_0",
        "\u{1} engine://materials/rust\u{2}",
    );
    write_cooked_assets(&folder, game_content, &[gate]);
    folder.write(&format!("{game_content}/cooked/older_build.passet"), moss);
    assert_eq!(packed_assets(&folder, &assets), [PARTICLE_DOT, rust]);
}

#[test]
fn a_package_leaves_out_the_engine_files_that_need_an_asset_the_game_does_not_use() {
    let folder = shipping_build();
    write_cooked_assets(&folder, "bin/content", &[(HERO_MESH, ""), (DAWN, "")]);
    for (name, text) in [
        ("plain", "{}"),
        ("hero", r#"{"model": "engine://models/hero"}"#),
        ("sky", r#"{"sky": "engine://skies/dawn"}"#),
        ("day", r#"{"prefab": "engine://prefabs/sky.prefab.json"}"#),
        ("typo", r#"{"sky": "engine://skies/dwan"}"#),
    ] {
        folder.write(&format!("engine/content/prefabs/{name}.prefab.json"), text);
    }
    let packed_prefabs = || -> Vec<String> {
        let files = packed_files(&folder);
        let prefab = |path: &String| {
            let name = path.strip_prefix("engine://prefabs/")?;
            Some(name.strip_suffix(".prefab.json")?.to_owned())
        };
        files.keys().filter_map(prefab).collect()
    };
    // A name that nothing has stays, for --content-check to report.
    assert_eq!(packed_prefabs(), ["plain", "typo"]);
    folder.write(LEVEL, r#"{"prefab": "engine://prefabs/day.prefab.json"}"#);
    assert_eq!(packed_prefabs(), ["day", "plain", "sky", "typo"]);
    folder.write(LEVEL, r#"{"model": "engine://models/hero"}"#);
    assert_eq!(packed_prefabs(), ["hero", "plain", "typo"]);
}

#[test]
fn a_game_that_names_an_engine_asset_that_does_not_exist_is_not_packaged() {
    let new_game = || {
        let folder = shipping_build();
        for content in ["engine/content", "bin/content"] {
            write_cooked_assets(&folder, content, &[(HERO_MESH, ""), (HERO_WALK, "")]);
        }
        write_all(
            &folder,
            &[
                ("engine/content/editor/prefabs/floor.prefab.json", "{}"),
                ("engine/content/ui/not_cooked.png", ""),
                (
                    LEVEL,
                    r#"{"model": "engine://models/hero", "mesh": "engine://primitives/box",
                        "material": "engine://materials/grid"}"#,
                ),
                (
                    "samples/demo/src/hero.rs",
                    r#"// Not a name: engine://models/...
                    play(AnimationClipPath::new("engine://models/hero/anim_Walk")); draw(format!("game://ui/{name}"));"#,
                ),
            ],
        );
        folder
    };
    package(&new_game()).unwrap();

    for (file, text, name) in [
        (
            "src/hero.rs",
            r#"play(format!("engine://models/hero/anim_{name}"));"#,
            "engine://models/hero/anim_",
        ),
        (
            "src/hero.rs",
            r#"icon.image = "engine://models/hero".to_owned() + "/anim_Walk";"#,
            "engine://models/hero",
        ),
        (
            "src/hero.rs",
            r#"show(PrefabPath::new("engine://editor/prefabs/floor.prefab.json"));"#,
            "engine://editor/prefabs/floor.prefab.json",
        ),
        (
            "content/scenes/level.scene.json",
            r#"{"mesh": "engine://models/hreo/mesh_0"}"#,
            "engine://models/hreo/mesh_0",
        ),
        (
            "content/scenes/level.scene.json",
            r#"{"image": "engine://ui/not_cooked.png"}"#,
            "engine://ui/not_cooked.png",
        ),
    ] {
        let folder = new_game();
        folder.write(&format!("samples/demo/{file}"), text);
        assert_fails(package(&folder), &format!("'{name}'"));
        assert!(!folder.path("package").exists());
    }
}

#[test]
fn each_level_of_a_game_lists_the_files_that_nothing_else_uses() {
    let folder = ContentFolder::new();
    let assets = [
        (
            "game://models/hero/hero.glb/mesh_0",
            r#""game://models/hero/hero.glb/mat_0""#,
        ),
        ("game://models/hero/hero.glb/mat_0", ""),
        ("game://models/hero/hero.glb/unused", ""),
        ("game://models/rock/rock.glb/mesh_0", ""),
        ("game://ui/icons/sword.png", ""),
        ("game://ui/badge.png", ""),
    ];
    write_cooked_assets(&folder, "show/content", &assets);
    write_all(
        &folder,
        &[
            ("show/content/scenes/ui.scene.json", "{}"),
            (
                "show/content/scenes/ui.scene/Hero.entity.json",
                r#"{"a": "game://prefabs/hero.prefab.json", "b": "game://models/rock/rock.glb"}"#,
            ),
            ("show/content/scenes/toon.scene.json", "{}"),
            (
                "show/content/scenes/toon.scene/Rock.entity.json",
                r#"{"b": "game://models/rock/rock.glb", "night": "game://scenes/toon/night.scene.json"}"#,
            ),
            ("show/content/scenes/toon/night.scene.json", "{}"),
            (
                "show/content/prefabs/hero.prefab.json",
                r#"{"model": "game://models/hero/hero.glb"}"#,
            ),
            ("show/content/models/hero/hero.glb", ""),
            ("show/content/models/hero/LICENSE.txt", ""),
            ("show/content/models/rock/LICENSE.txt", ""),
            ("show/content/ui/icons/sword.png", ""),
            ("show/content/ui/badge.png", ""),
            (
                "show/content/ui/styles.json",
                r#"{"font": "game://fonts/title.ttf"}"#,
            ),
            ("show/content/fonts/title.ttf", ""),
            (
                "show/content/playtests/ui.playtest.json",
                r#"{"scene": "game://scenes/ui.scene.json"}"#,
            ),
            (
                "show/src/toon_show/icons.rs",
                r#"format!("game://ui/icons/{name}.png")"#,
            ),
            ("show/src/lib.rs", r#"show("game://ui/badge.png");"#),
        ],
    );
    let mut levels = find_level_files(&folder.path("show")).unwrap();
    assert_eq!(
        levels.remove("toon").unwrap(),
        [
            "cooked/asset4.passet",
            "scenes/toon.scene.json",
            "scenes/toon.scene/Rock.entity.json",
            "scenes/toon/night.scene.json",
            "ui/icons/sword.png",
        ]
    );
    assert_eq!(
        levels.remove("ui").unwrap(),
        [
            "cooked/asset0.passet",
            "cooked/asset1.passet",
            "cooked/asset2.passet",
            "models/hero/LICENSE.txt",
            "models/hero/hero.glb",
            "prefabs/hero.prefab.json",
            "scenes/ui.scene.json",
            "scenes/ui.scene/Hero.entity.json",
        ]
    );
    assert!(levels.is_empty());
}

#[test]
fn code_and_materials_that_name_local_content_are_refused() {
    for (file, text) in [
        (
            DEMO_CODE,
            r#"MeshPath::new("engine://local/models/private.glb/mesh_0")"#,
        ),
        (
            DEMO_CODE,
            r#"MeshPath::new("game://local/models/private.glb/mesh_0")"#,
        ),
        (
            "samples/demo/content/materials/wall.material.json",
            r#"{"albedo_texture": "game://local/wall.png"}"#,
        ),
    ] {
        let folder = shipping_build();
        folder.write(file, text);
        let error = assert_fails(package(&folder), "://local/");
        assert_eq!(error.code, ErrorCode::Refused);
        assert!(!folder.path("package").exists());
    }
}
