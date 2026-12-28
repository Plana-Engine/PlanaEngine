use std::fs;
use std::path::{Path, PathBuf};

use plana_cli::game::{GameFolder, find_game};
use plana_cli::new_game::{add_code, explain_bad_name, make_game};
use plana_core::error::Result;
use plana_launch::project::GameProject;

fn template() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../games/template_3d")
}

fn make(folder: &Path, display_name: Option<&str>) -> Result<()> {
    make_game(&template(), folder, display_name)
}

fn open(folder: &Path) -> GameFolder {
    GameFolder {
        path: folder.to_owned(),
        project: GameProject::read(folder).unwrap(),
        is_outside: true,
    }
}

/// Every file in the folder, with its text.
fn read_files(folder: &Path) -> Vec<(PathBuf, String)> {
    let mut files = Vec::new();
    for entry in fs::read_dir(folder).unwrap() {
        let path = entry.unwrap().path();
        if path.is_dir() {
            files.extend(read_files(&path));
        } else {
            let text = fs::read_to_string(&path).unwrap();
            files.push((path, text));
        }
    }
    files
}

fn assert_names_no_template(folder: &Path) {
    for (file, text) in read_files(folder) {
        for old in ["template_3d", "Template3d", "빈 게임"] {
            assert!(!text.contains(old), "{} names {old}", file.display());
        }
    }
}

#[test]
fn a_new_game_has_content_and_no_code() {
    let folder = tempfile::tempdir().unwrap();
    let game = folder.path().join("space_race");
    make(&game, Some("The \"Last\" 경주")).unwrap();
    let project = GameProject::read(&game).unwrap();
    assert_eq!(project.name, "space_race");
    assert_eq!(project.display_name, "The \"Last\" 경주");
    assert_eq!(project.description, "");
    assert!(game.join("content/scenes/main.scene.json").is_file());
    assert!(!game.join("content/cooked").exists());
    assert!(!game.join("Cargo.toml").exists());
    assert!(!game.join("src").exists());
    assert_names_no_template(&game);
}

#[test]
fn code_is_added_once_and_named_after_the_game() {
    let folder = tempfile::tempdir().unwrap();
    let game = folder.path().join("space_race");
    make(&game, None).unwrap();
    add_code(&open(&game)).unwrap();
    let code = fs::read_to_string(game.join("src/lib.rs")).unwrap();
    assert!(code.contains("pub struct SpaceRace;"));
    let manifest = fs::read_to_string(game.join("Cargo.toml")).unwrap();
    assert!(manifest.contains("name = \"space_race\""));
    assert_names_no_template(&game);

    fs::write(game.join("src/lib.rs"), "my rules").unwrap();
    assert!(add_code(&open(&game)).is_err());
    let code = fs::read_to_string(game.join("src/lib.rs")).unwrap();
    assert_eq!(code, "my rules");
}

#[test]
fn a_new_game_takes_no_folder_with_files_and_no_bad_name() {
    let folder = tempfile::tempdir().unwrap();
    let used = folder.path().join("used");
    fs::create_dir(&used).unwrap();
    fs::write(used.join("mine.txt"), "mine").unwrap();
    assert!(make(&used, None).is_err());
    assert_eq!(read_files(&used).len(), 1);
    for name in [
        "SpaceRace",
        "space-race",
        "2d_game",
        "",
        "struct",
        "core",
        "con",
        "plana",
        "plana_core",
        "template_3d",
    ] {
        assert!(explain_bad_name(name).is_some(), "{name}");
    }
    assert_eq!(explain_bad_name("space_race_2"), None);
    let bad = folder.path().join("SpaceRace");
    assert!(make(&bad, None).is_err());
    assert!(!bad.exists());
}

#[test]
fn a_game_is_found_by_its_folder() {
    let folder = tempfile::tempdir().unwrap();
    let game = folder.path().join("space_race");
    make(&game, None).unwrap();
    let found = find_game(game.to_str().unwrap()).unwrap();
    assert_eq!(found.project.name, "space_race");
    assert!(found.is_outside);
    assert!(find_game(folder.path().to_str().unwrap()).is_err());
    let unknown = find_game("space_race").unwrap_err();
    assert!(
        unknown.message.contains("./space_race"),
        "{}",
        unknown.message
    );
}

/// The sources of an engine whose only game is the template.
fn sources() -> tempfile::TempDir {
    let folder = tempfile::tempdir().unwrap();
    for file in ["Cargo.toml", "README.md", "plana_project.json"]
        .map(PathBuf::from)
        .into_iter()
        .chain(["src", "tests", "content/scenes"].iter().flat_map(|part| {
            read_files(&template().join(part))
                .into_iter()
                .map(|(file, _)| file.strip_prefix(template()).unwrap().to_owned())
        }))
    {
        let copy = folder.path().join("games/template_3d").join(&file);
        fs::create_dir_all(copy.parent().unwrap()).unwrap();
        fs::copy(template().join(&file), copy).unwrap();
    }
    fs::create_dir_all(folder.path().join("engine/render")).unwrap();
    let manifest = template().join("../../Cargo.toml");
    fs::copy(manifest, folder.path().join("Cargo.toml")).unwrap();
    let lock = "[[package]]\nname = \"serde\"\n";
    fs::write(folder.path().join("Cargo.lock"), lock).unwrap();
    folder
}

#[test]
fn a_new_game_in_the_sources_of_the_engine_is_a_crate_of_their_workspace() {
    let sources = sources();
    let games = sources.path().join("games");
    let make = |name: &str| {
        make_game(
            &games.join("template_3d"),
            &games.join(name),
            Some("The \"Last\" 경주"),
        )
    };
    make("arena").unwrap();
    let game = games.join("arena");
    let manifest = fs::read_to_string(game.join("Cargo.toml")).unwrap();
    assert!(manifest.contains("name = \"arena\""));
    let code = fs::read_to_string(game.join("src/lib.rs")).unwrap();
    assert!(code.contains("pub struct Arena;"));
    assert!(!game.join("AGENTS.md").exists());
    let project = GameProject::read(&game).unwrap();
    assert_eq!(project.display_name, "The \"Last\" 경주");
    assert_names_no_template(&game);
    let workspace = fs::read_to_string(sources.path().join("Cargo.toml")).unwrap();
    for game in ["arena", "template_3d"] {
        let entry = format!("\"games/{game}\",");
        let entries = workspace.lines().filter(|line| line.trim() == entry);
        assert_eq!(entries.count(), 2, "{workspace}");
    }

    let order = fs::read_to_string(game.join("tests/system_order.txt")).unwrap();
    let systems = order.lines().filter(|line| !line.starts_with(' '));
    let inputs: Vec<_> = systems.filter(|line| line.starts_with("Input ")).collect();
    assert!(inputs.is_sorted(), "{inputs:?}");
    assert!(inputs.contains(&"Input arena.spawn_players"));

    for (name, reason) in [("serde", "a library"), ("render", "a part")] {
        let error = make(name).unwrap_err();
        assert!(error.message.contains(reason), "{}", error.message);
        assert!(!games.join(name).exists());
    }
}
