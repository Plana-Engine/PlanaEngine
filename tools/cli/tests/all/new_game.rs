use std::fs;
use std::path::{Path, PathBuf};

use plana_cli::game::{GameFolder, find_game};
use plana_cli::new_game::{add_code, explain_bad_name, make_game};
use plana_cli::old_content::current_content_version;
use plana_core::error::Result;
use plana_launch::project::GameProject;

fn template() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../samples/template_3d")
}

pub fn make(folder: &Path, display_name: Option<&str>) -> Result<PathBuf> {
    make_game(&template(), folder, display_name)
}

/// As `find_game` does, but converts nothing: the folder may be one of the repository.
pub fn open(folder: &Path) -> GameFolder {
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
    let agents = fs::read_to_string(game.join("AGENTS.md")).unwrap();
    assert_eq!(agents.lines().next(), Some("# The \"Last\" 경주"));
    let documents: Vec<_> = fs::read_dir(&game)
        .unwrap()
        .map(|entry| entry.unwrap().path())
        .filter(|path| path.extension().is_some_and(|ext| ext == "md"))
        .collect();
    assert_eq!(documents, [game.join("AGENTS.md")]);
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
    assert!(game.join("src/pause.rs").exists());
    assert!(game.join("src/pause_view_model.rs").exists());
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
fn a_broken_template_leaves_nothing_behind() {
    let folder = tempfile::tempdir().unwrap();
    let broken = folder.path().join("engine/samples/template_3d");
    fs::create_dir_all(broken.join("content")).unwrap();
    fs::write(broken.join("content/pond.json"), "{}").unwrap();
    fs::write(broken.join("template_3d.plana"), "{ broken").unwrap();
    let game = folder.path().join("space_race");
    let error = make_game(&broken, &game, None).unwrap_err();
    assert!(error.message.contains("template_3d.plana"), "{error}");
    assert!(!game.exists());
    make(&game, None).unwrap();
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

#[test]
fn no_new_game_lies_in_the_engines_folder() {
    for place in ["../arena", "../../arena"] {
        let game = template().join(place);
        let error = make(&game, None).unwrap_err();
        assert!(error.message.contains("outside"), "{}", error.message);
        assert!(!game.exists());
    }
}

#[test]
fn a_game_from_before_plana_files_opens_and_has_one_afterwards() {
    let folder = tempfile::tempdir().unwrap();
    let game = folder.path().join("space_race");
    make(&game, None).unwrap();
    let project_file = game.join("space_race.plana");
    let old = game.join("plana_project.json");
    fs::rename(&project_file, &old).unwrap();
    let found = find_game(game.to_str().unwrap()).unwrap();
    assert_eq!(found.project.name, "space_race");
    assert!(project_file.is_file());
    assert!(!old.exists());
}

#[test]
fn the_scenes_of_an_old_game_are_divided_when_it_opens() {
    let folder = tempfile::tempdir().unwrap();
    let game = folder.path().join("space_race");
    make(&game, None).unwrap();
    let project_file = game.join("space_race.plana");
    let project = fs::read_to_string(&project_file).unwrap();
    let version = format!("  \"content_version\": {},\n", current_content_version());
    assert!(project.contains(&version), "{project}");
    fs::write(&project_file, project.replace(&version, "")).unwrap();
    let crates = r#"{"name": "Crate", "components": {}}, {"name": "Lid", "components": {"ChildOf": {"parent": "Crate"}}}"#;
    let old = format!(r#"{{"schema_version": 5, "scene_name": "old", "entities": [{crates}]}}"#);
    let scenes = game.join("content/scenes");
    for (scene, text) in [("old", old.as_str()), ("broken", "{")] {
        fs::write(scenes.join(format!("{scene}.scene.json")), text).unwrap();
    }
    let main = fs::read(scenes.join("main.scene.json")).unwrap();

    for _ in 0..2 {
        find_game(game.to_str().unwrap()).unwrap();
        let header = fs::read_to_string(scenes.join("old.scene.json")).unwrap();
        assert!(header.contains("\"old\"") && !header.contains("entities"));
        let entities = fs::read_to_string(scenes.join("old.scene/Crate.entity.json")).unwrap();
        assert!(entities.contains("\"Crate\"") && entities.contains("\"Lid\""));
        assert_eq!(fs::read(scenes.join("broken.scene.json")).unwrap(), b"{");
        assert_eq!(fs::read(scenes.join("main.scene.json")).unwrap(), main);
    }
}
