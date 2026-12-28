//! The pictures in the Editor's tiles, which this program renders for it.

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use plana_agent::EditorCommands;
use plana_core::hash::hash_string64;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::History;
use plana_editor::dialogs::{EditorDialog, LoadScene};
use plana_editor::panels::EditorContent;
use plana_editor::{EditorOptions, ProgramStart, RunningEditor};
use plana_pictures::file::read_png;
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_render::Picture;
use plana_runtime::config::{GraphicsMode, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_world::world::World;
use tempfile::TempDir;

const CRATE: &str = "game://prefabs/crate.prefab.json";
const YARD: &str = "game://scenes/yard.scene.json";

fn write_game(game: &Path) {
    let entity = |uuid: &str, components| {
        json_object! { "uuid": uuid, "name": "Crate", "components": components }
    };
    let bare = json_object! {
        "Transform": Json::object(),
        "Mesh": json_object! { "mesh_asset_path": "engine://primitives/box" },
    };
    let placed = json_object! {
        "Transform": Json::object(),
        "Prefab": json_object! { "path": CRATE },
    };
    for (path, uuid, components) in [
        (
            "prefabs/crate.prefab.json",
            "5d2e8f41-7a3b-4c6d-9e10-2f3a4b5c6d7e",
            bare,
        ),
        (
            "scenes/yard.scene.json",
            "5d2e8f41-7a3b-4c6d-9e10-2f3a4b5c6d7f",
            placed,
        ),
    ] {
        let file = game.join(path);
        fs::create_dir_all(file.parent().unwrap()).unwrap();
        let content = json_object! {
            "schema_version": 5, "entities": vec![entity(uuid, components)],
        };
        fs::write(file, content.to_canonical_text()).unwrap();
    }
}

/// `None` on a machine that cannot draw.
fn open_editor(folder: &Path) -> Option<(EditorCommands, RunningEditor)> {
    let mut config = RuntimeConfig {
        platform: PlatformConfig {
            mode: PlatformMode::Headless,
            ..PlatformConfig::default()
        },
        scene: Some(YARD.to_owned()),
        ..RuntimeConfig::default()
    };
    // The shaders are found from the program's folder.
    let program = Path::new(env!("CARGO_BIN_EXE_plana"));
    config.files.executable_folder = program.parent().unwrap().into();
    config.graphics.mode = GraphicsMode::Required;
    let content = concat!(env!("CARGO_MANIFEST_DIR"), "/../../engine/content");
    config.files.content_root = Some(content.into());
    config.files.game_content_root = Some(folder.join("game"));
    config.files.capture_folder = Some(folder.join("captures"));
    config.files.save_folder = Some(folder.join("saves"));
    let runtime = match Runtime::new(config, None) {
        Ok(runtime) => runtime,
        Err(error) => {
            println!("SKIP: {error}");
            return None;
        }
    };
    let history = History::new(History::DEFAULT_CAPACITY);
    let mut commands = EditorCommands::new(runtime, history);
    let options = EditorOptions {
        starts_paused: true,
        start: Some(ProgramStart {
            program: program.into(),
            ..ProgramStart::default()
        }),
        ..EditorOptions::default()
    };
    let editor = RunningEditor::start(&mut commands, options).unwrap();
    Some((commands, editor))
}

fn list_pictures(folder: &Path, label: &str) -> Vec<PathBuf> {
    let pictures = fs::read_dir(folder.join("captures/thumbnails")).unwrap();
    let pictures = pictures.map(|entry| entry.unwrap().path());
    let has_label = |path: &PathBuf| {
        let name = path.file_name().unwrap().to_string_lossy();
        name.starts_with(label)
    };
    pictures.filter(has_label).collect()
}

fn pixel(picture: &Picture, x: u32, y: u32) -> &[u8] {
    let start = ((y * picture.width + x) * 4) as usize;
    &picture.rgba8[start..start + 3]
}

#[test]
fn the_editor_shows_what_its_program_renders_of_prefabs_and_scenes() {
    let folder = TempDir::new().unwrap();
    let folder = folder.path();
    write_game(&folder.join("game"));
    let name_hash = hash_string64(CRATE);
    let old = format!("captures/thumbnails/crate-{name_hash:016x}-0.png");
    let old = folder.join(old);
    fs::create_dir_all(old.parent().unwrap()).unwrap();
    fs::write(&old, "of an earlier crate").unwrap();
    let Some((mut commands, editor)) = open_editor(folder) else {
        return;
    };
    let wait_until = |commands: &mut EditorCommands, is_shown: &dyn Fn(&World) -> bool| {
        const LONGEST: Duration = Duration::from_secs(240);
        let start = Instant::now();
        while !is_shown(editor.borrow().shell().views()) {
            assert!(start.elapsed() < LONGEST, "no picture came");
            commands.step_frame().unwrap();
            std::thread::sleep(Duration::from_millis(20));
        }
    };

    let page = "page_content_browser";
    editor.borrow_mut().shell_mut().select_page(page);
    wait_until(&mut commands, &|views| {
        let tiles = &views.resource::<EditorContent>().unwrap().tiles;
        tiles
            .iter()
            .any(|tile| tile.path == CRATE && !tile.texture.is_empty())
    });
    let pictures = list_pictures(folder, "crate-");
    assert_eq!(pictures.len(), 1, "{pictures:?}");
    assert_ne!(pictures[0], old);
    let picture = read_png(&pictures[0]).unwrap();
    assert_eq!((picture.width, picture.height), (128, 128));
    assert_ne!(pixel(&picture, 64, 64), pixel(&picture, 2, 2));

    editor
        .borrow_mut()
        .act(&mut commands, |cx, _| cx.open_dialog(LoadScene));
    wait_until(&mut commands, &|views| {
        let tiles = &views.resource::<EditorDialog>().unwrap().tiles;
        tiles
            .iter()
            .any(|tile| tile.path == YARD && !tile.texture.is_empty())
    });
    let pictures = list_pictures(folder, "yard-");
    let picture = read_png(&pictures[0]).unwrap();
    assert_eq!((picture.width, picture.height), (416, 234));
}
