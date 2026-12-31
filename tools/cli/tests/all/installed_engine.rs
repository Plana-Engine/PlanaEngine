//! The program in an installed engine, which plays, builds and packages a game that lies elsewhere, and in a checkout,
//! which packages its games. The compiler, the cooker and the player are scripts, which Windows cannot start;
//! `check_release.py` does the same with the real ones.

use std::fs;
use std::os::unix::fs::{PermissionsExt as _, symlink};
use std::path::{Path, PathBuf};
use std::process::Command;

use plana_platform::disk::real_path;
use plana_platform::known_games::KnownGames;
use plana_runtime::game_library::library_file_name;
use tempfile::TempDir;

const COMPILER: &str = r#"#!/bin/sh
echo "$*" >> "ENGINE/built.txt"
if grep -q broken src/lib.rs; then
    echo "warning: before it" >&2
    echo "error: broken code" >&2
    exit 1
fi
mkdir -p target/debug target/release
cp "ENGINE/TEMPLATE" "target/debug/STAR"
cp "ENGINE/TEMPLATE" "target/release/STAR"
"#;
const COOKER: &str = r#"#!/bin/sh
echo "$*" >> "ENGINE/cooked.txt"
if [ "$1" = --package ]; then
    mkdir -p "$8/Data"
    cp "$6/plana_star" "$8"
fi
test ! -f "$2/wrong.png" && echo "{}"
"#;
const PLAYER: &str = "#!/bin/sh\necho \"$*\" > played.txt\n";

struct InstalledEngine(TempDir);

fn write_program(file: &Path, text: &str) {
    fs::create_dir_all(file.parent().unwrap()).unwrap();
    fs::write(file, text).unwrap();
    fs::set_permissions(file, fs::Permissions::from_mode(0o700)).unwrap();
}

/// The folder of the libraries that cargo built with this test.
fn built_libraries() -> PathBuf {
    let test = std::env::current_exe().unwrap();
    let name = library_file_name("template_3d");
    let mut parents = test.ancestors();
    let built = parents.find(|parent| parent.join(&name).is_file());
    built.expect("cargo builds the template").to_owned()
}

impl InstalledEngine {
    fn new() -> Self {
        let engine = Self(tempfile::tempdir().unwrap());
        let root = engine.path("engine");
        let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let repository = repository.canonicalize().unwrap();
        fs::create_dir_all(&root).unwrap();
        fs::copy(env!("CARGO_BIN_EXE_plana"), root.join("plana")).unwrap();
        for library in ["plana_dylib", "template_3d"].map(library_file_name) {
            fs::copy(built_libraries().join(&library), root.join(&library)).unwrap();
        }
        for (part, place) in [
            (repository.join("samples"), "samples"),
            (repository.join("engine/render/shaders"), "shaders"),
        ] {
            symlink(part, root.join(place)).unwrap();
        }
        let content = root.join("content");
        fs::create_dir_all(content.join("cooked")).unwrap();
        let manifest = r#"{"schema_version": 3, "assets": {}, "models": {}}"#;
        fs::write(content.join("cooked/asset_manifest.json"), manifest).unwrap();
        let parts = fs::read_dir(repository.join("engine/content")).unwrap();
        for part in parts
            .map(Result::unwrap)
            .filter(|part| part.file_name() != "cooked")
        {
            symlink(part.path(), content.join(part.file_name())).unwrap();
        }
        engine
    }
    fn with_tools(self) -> Self {
        let root = self.path("engine");
        let script = |text: &str| {
            let text = text.replace("ENGINE", root.to_str().unwrap());
            let text = text.replace("TEMPLATE", &library_file_name("template_3d"));
            text.replace("STAR", &library_file_name("star"))
        };
        write_program(&root.join("rust/bin/cargo"), &script(COMPILER));
        write_program(&root.join("plana_cooker"), &script(COOKER));
        write_program(&root.join("plana_player"), &script(PLAYER));
        for file in ["sdk/externs.txt", "sdk/flags.txt", "licenses/glam.txt"] {
            fs::create_dir_all(root.join(file).parent().unwrap()).unwrap();
            fs::write(root.join(file), "").unwrap();
        }
        self
    }
    fn path(&self, path: &str) -> PathBuf {
        self.0.path().join(path)
    }
    fn read(&self, path: &str) -> String {
        fs::read_to_string(self.path(path)).unwrap_or_default()
    }
    /// The exit code and what it wrote. Paths of games are from the folder that the engine's lies in too.
    fn run(&self, arguments: &[&str]) -> (Option<i32>, String) {
        let mut plana = Command::new(self.path("engine/plana"));
        plana.current_dir(self.0.path()).args(arguments);
        // Else the test's games stand in the list of whoever runs it.
        plana.env("XDG_DATA_HOME", self.path("user"));
        let answer = plana.output().unwrap();
        let log = String::from_utf8([answer.stdout, answer.stderr].concat()).unwrap();
        (answer.status.code(), log)
    }
    #[track_caller]
    fn succeed(&self, arguments: &[&str]) {
        let (exit, log) = self.run(arguments);
        assert_eq!(exit, Some(0), "{log}");
    }
    #[track_caller]
    fn fail(&self, arguments: &[&str], reason: &str) {
        let (exit, log) = self.run(arguments);
        assert_ne!(exit, Some(0), "{log}");
        assert!(log.contains(reason), "{log}");
    }
}

#[test]
fn a_game_without_code_plays_without_a_compiler() {
    let engine = InstalledEngine::new();
    engine.succeed(&["--new-game", "star"]);
    engine.succeed(&["--game", "./star", "--frames", "2"]);
    engine.succeed(&["--game", "template_3d", "--frames", "2"]);
    engine.fail(&["--game", "star", "--frames", "2"], "./star");
    engine.fail(&["--game", "./no_star", "--frames", "2"], "no_star");

    engine.succeed(&["--game", "./star", "--add-code"]);
    let reason = "the launcher installs them";
    engine.fail(&["--game", "./star", "--frames", "2"], reason);
    let template = library_file_name("template_3d");
    fs::remove_file(engine.path("engine").join(template)).unwrap();
    let play = ["--game", "template_3d", "--frames", "2"];
    engine.fail(&play, "'template_3d' is not built");
}

#[test]
fn a_game_is_remembered_once_it_is_made_or_run() {
    let engine = InstalledEngine::new();
    let known = KnownGames {
        list_file: engine.path("user/plana/known_games.json"),
        usual_folders: Vec::new(),
    };
    let [star, moon] = ["star", "far/moon"].map(|game| real_path(&engine.path(game)));
    engine.succeed(&["--new-game", "star"]);
    assert_eq!(known.find(), [&*star]);
    engine.succeed(&["--new-game", "far/moon"]);
    assert_eq!(known.find(), [&*star, &*moon]);
    fs::remove_file(&known.list_file).unwrap();
    engine.succeed(&["--game", "far/moon", "--frames", "2"]);
    engine.succeed(&["--game", "engine/samples/template_3d", "--frames", "2"]);
    assert_eq!(known.find(), [moon]);
}

#[test]
fn an_engine_without_samples_says_where_it_looked_for_them() {
    let engine = InstalledEngine::new();
    fs::remove_file(engine.path("engine/samples")).unwrap();
    let programs = engine.path("engine").display().to_string();
    engine.fail(&["--new-game", "star"], &programs);
}

#[test]
fn the_code_of_a_game_is_built_when_the_game_opens() {
    let engine = InstalledEngine::new().with_tools();
    engine.succeed(&["--new-game", "star"]);
    engine.succeed(&["--game", "./star", "--frames", "2"]);
    engine.succeed(&["--game", "engine/samples/template_3d", "--frames", "2"]);
    assert_eq!(engine.read("engine/built.txt"), "");
    let star = engine.path("star").join("content");
    let cooked = format!("--content {}\n", star.display());
    assert_eq!(engine.read("engine/cooked.txt"), cooked);

    engine.succeed(&["--game", "./star", "--add-code"]);
    engine.succeed(&["--game", "./star", "--frames", "2"]);
    assert_eq!(engine.read("engine/built.txt"), "build --color never\n");
    fs::write(engine.path("star/src/lib.rs"), "broken").unwrap();
    let (exit, log) = engine.run(&["--game", "./star", "--frames", "2"]);
    assert_ne!(exit, Some(0));
    assert!(log.contains("error: broken code"), "{log}");
    assert!(!log.contains("before it"), "{log}");
}

#[test]
fn the_tests_of_a_game_run_with_the_compiler_of_the_engine() {
    let engine = InstalledEngine::new().with_tools();
    engine.succeed(&["--new-game", "star"]);
    let test = ["--game", "./star", "--test"];
    engine.fail(&test, "no code to test");
    engine.fail(&["--game", "template_3d", "--test"], "cargo test");
    engine.succeed(&["--game", "./star", "--add-code"]);
    engine.succeed(&test);
    let asked = "test --color never --no-fail-fast -- --show-output\n";
    assert_eq!(engine.read("engine/built.txt"), asked);
    fs::write(engine.path("star/src/lib.rs"), "broken").unwrap();
    engine.fail(&test, "error: broken code");
}

#[test]
fn a_wrong_asset_of_a_game_fails_its_check() {
    const REASON: &str = "Some assets are wrong";
    let engine = InstalledEngine::new().with_tools();
    engine.succeed(&["--new-game", "star"]);
    let check = ["--game", "./star", "--content-check"];
    // It can fail for what the engine's own content lacks when nobody cooked that.
    let (_, log) = engine.run(&check);
    assert!(!log.contains(REASON), "{log}");
    fs::write(engine.path("star/content/wrong.png"), "").unwrap();
    engine.fail(&check, REASON);
}

#[test]
fn a_package_is_made_in_a_new_folder_outside_the_game() {
    if std::env::var_os("PLANA_SLANG_DIR").is_none() {
        println!("SKIP: the Slang compiler is not here");
        return;
    }
    let engine = InstalledEngine::new().with_tools();
    engine.succeed(&["--new-game", "star"]);
    let package = |folder| ["--game", "./star", "--package", folder];
    engine.fail(&package("star/package"), "outside the folder of its game");
    engine.fail(&package("engine"), "already holds files");
    assert_eq!(engine.read("engine/cooked.txt"), "");

    engine.succeed(&["--game", "./star", "--add-code"]);
    let libstd = format!("libstd-1{}", std::env::consts::DLL_SUFFIX);
    for file in [&libstd, "std-notes.txt"] {
        fs::write(engine.path("engine").join(file), "").unwrap();
    }
    engine.succeed(&package("out"));
    assert_eq!(
        engine.read("engine/built.txt"),
        "build --color never --release\n"
    );
    let files = fs::read_dir(engine.path("out")).unwrap();
    let mut files: Vec<_> = files.map(|file| file.unwrap().file_name()).collect();
    files.sort();
    let [star, dylib] = ["star", "plana_dylib"].map(library_file_name);
    let expected = ["Data", &dylib, &star, &libstd, "plana_star", "played.txt"];
    assert_eq!(files, expected);
    assert!(engine.path("out/Data/star.plana").is_file());
    assert_eq!(engine.read("out/played.txt"), "--content-check\n");
    let made = engine.path("star/target/package");
    assert!(made.join("licenses/glam.txt").is_file());
    assert!(made.join("shaders/cooked").is_dir());
    // The engine has no sources to cook again.
    assert!(made.join("content/cooked/asset_manifest.json").is_file());
    let cooked = engine.read("engine/cooked.txt");
    let cooks = cooked.lines().filter(|line| line.starts_with("--content"));
    assert!(
        cooks.eq([format!(
            "--content {} --output {} --compress-textures",
            engine.path("star/content").display(),
            made.join("samples/star/content/cooked").display()
        )]),
        "{cooked}"
    );

    fs::remove_file(engine.path("engine/plana_player")).unwrap();
    engine.fail(&package("second"), "plana_player is missing");
}

/// Stands in for cargo in a checkout, and for all that it builds there.
const CHECKOUT_CARGO: &str = r#"#!/bin/sh
echo "$*" >> "ROOT/built.txt"
if [ "$1" = about ]; then
    if [ -f "ROOT/no_about" ]; then exit 1; fi
    for last; do :; done
    echo licenses > "$last"
    exit 0
fi
echo "   Compiling plana_core" >&2
if [ -f "ROOT/broken" ]; then
    echo "error: the first cause" >&2
    for line in $(seq 100); do echo "warning: $line" >&2; done
    exit 101
fi
mkdir -p target/release
cd target/release
cp "ROOT/cook.sh" plana_cooker
cp "ROOT/play.sh" plana_player
printf '#!/bin/sh\nmkdir -p "$2"\necho "$*" >> "ROOT/shaders.txt"\n' > plana
chmod +x plana
echo new > DYLIB
echo new > GAME
"#;

#[test]
fn a_game_of_the_checkout_is_packaged_from_a_new_release_build() {
    let folder = tempfile::tempdir().unwrap();
    let root = folder.path().canonicalize().unwrap();
    let checkout = root.join("checkout");
    let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let repository = repository.canonicalize().unwrap();
    let script = |text: &str| {
        text.replace("ROOT", root.to_str().unwrap())
            .replace("ENGINE", root.to_str().unwrap())
            .replace("plana_star", "plana_template_3d")
            .replace("DYLIB", &library_file_name("plana_dylib"))
            .replace("GAME", &library_file_name("template_3d"))
    };
    write_program(&root.join("bin/cargo"), &script(CHECKOUT_CARGO));
    write_program(&root.join("cook.sh"), &script(COOKER));
    write_program(&root.join("play.sh"), PLAYER);
    let programs = checkout.join("target/debug");
    fs::create_dir_all(checkout.join("samples")).unwrap();
    fs::create_dir_all(checkout.join("engine/render")).unwrap();
    fs::create_dir_all(&programs).unwrap();
    fs::write(checkout.join("Cargo.lock"), "").unwrap();
    for part in [
        "samples/template_3d",
        "engine/render/shaders",
        "engine/content",
    ] {
        symlink(repository.join(part), checkout.join(part)).unwrap();
    }
    fs::copy(env!("CARGO_BIN_EXE_plana"), programs.join("plana")).unwrap();
    for library in ["plana_dylib", "template_3d"].map(library_file_name) {
        fs::copy(built_libraries().join(&library), programs.join(&library)).unwrap();
    }
    let package = |output: &str| {
        let path = std::env::var("PATH").unwrap();
        let path = format!("{}:{path}", root.join("bin").display());
        let mut plana = Command::new(programs.join("plana"));
        plana.current_dir(&root).env("PATH", path);
        plana.args(["--game", "template_3d", "--package", output]);
        let answer = plana.output().unwrap();
        let log = String::from_utf8([answer.stdout, answer.stderr].concat()).unwrap();
        (answer.status.success(), log)
    };
    let read = |file: &str| fs::read_to_string(root.join(file)).unwrap_or_default();

    let (is_done, log) = package("checkout/out");
    assert!(!is_done && log.contains("outside the checkout"), "{log}");
    assert_eq!(read("built.txt"), "");
    fs::write(root.join("no_about"), "").unwrap();
    let (is_done, log) = package("out");
    let release = fs::read_to_string(repository.join(".github/workflows/release.yml")).unwrap();
    let (_, version) = release.split_once("CARGO_ABOUT_VERSION: \"").unwrap();
    let (version, _) = version.split_once('"').unwrap();
    let advice = format!("cargo install --locked --features cli cargo-about@{version})");
    assert!(!is_done && log.contains(&advice), "{log}");
    assert!(!read("built.txt").contains("build "), "{log}");
    fs::remove_file(root.join("no_about")).unwrap();

    fs::write(root.join("broken"), "").unwrap();
    let (is_done, log) = package("out");
    let (progress, failure) = log.split_once("[ERROR]").unwrap();
    assert!(
        !is_done && progress.contains("Compiling plana_core"),
        "{log}"
    );
    assert!(failure.contains("error: the first cause"), "{log}");
    assert!(!failure.contains("Compiling plana_core"), "{log}");
    fs::remove_file(root.join("broken")).unwrap();

    let (is_done, log) = package("out");
    assert!(is_done, "{log}");
    assert!(read("built.txt").ends_with("build --color never --locked --release\n"));
    for library in ["plana_dylib", "template_3d"].map(library_file_name) {
        assert_eq!(read(&format!("out/{library}")), "new\n");
    }
    assert_eq!(read("out/played.txt"), "--content-check\n");
    let licenses = "checkout/target/package/licenses/libraries.txt";
    assert_eq!(read(licenses), "licenses\n");
    let shaders = read("shaders.txt");
    assert!(shaders.contains("samples/template_3d/content"), "{shaders}");
}
