use std::fs;
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard};

use plana_core::error::{Error, ErrorCode, Result};
use plana_launcher::installation::Installation;
use plana_launcher::manifest::{
    ReleaseAsset, ReleaseFile, ReleaseManifest, ReleasePack, ReleaseProduct,
};
use plana_launcher::page::{PageContext, PageMode, page_json};
use plana_launcher::session::{
    LauncherPhase, LauncherSession, LauncherState, ProductMode, product_arguments,
};
use plana_launcher::source::ReleaseSource;
use plana_platform::download::sha256_hex;

use crate::release;

pub fn put(file: &Path, text: &str) {
    fs::create_dir_all(file.parent().unwrap()).unwrap();
    fs::write(file, text).unwrap();
}

/// Releases in a folder, as GitHub serves them.
struct FolderReleases {
    folder: PathBuf,
    offer: Mutex<Offer>,
}

struct Offer {
    latest: ReleaseManifest,
    downloaded: Vec<String>,
    network: Network,
}

#[derive(Clone, Copy, PartialEq)]
enum Network {
    Works,
    Offline,
    StopsHalfway,
    Damages,
}

impl ReleaseSource for FolderReleases {
    fn fetch_latest_manifest(&self, _: &AtomicBool) -> Result<String> {
        let offer = self.offer.lock().unwrap();
        if offer.network == Network::Offline {
            return Err(Error::not_found("no network"));
        }
        Ok(offer.latest.to_text())
    }

    fn download(
        &self,
        asset: &ReleaseAsset,
        target: &Path,
        stop: &AtomicBool,
        on_bytes: &mut dyn FnMut(u64),
    ) -> Result<()> {
        let mut offer = self.offer.lock().unwrap();
        let mut bytes = fs::read(self.folder.join(&asset.file_name)).unwrap();
        if offer.network == Network::Damages {
            *bytes.last_mut().unwrap() ^= 1;
        }
        let mut file = fs::File::options()
            .append(true)
            .create(true)
            .open(target)
            .unwrap();
        let rest = &bytes[file.metadata().unwrap().len() as usize..];
        for piece in rest.chunks(rest.len().div_ceil(2)) {
            file.write_all(piece).unwrap();
            on_bytes(piece.len() as u64);
            if offer.network == Network::StopsHalfway || stop.load(Ordering::Relaxed) {
                return Err(Error::new(ErrorCode::Cancelled, "stopped"));
            }
        }
        offer.downloaded.push(asset.file_name.clone());
        Ok(())
    }
}

const NONE: [&str; 0] = [];

pub type Files<'a> = &'a [(&'a str, &'a str)];

pub struct Engine {
    pub folder: tempfile::TempDir,
    releases: Arc<FolderReleases>,
    pub session: LauncherSession,
}

impl Engine {
    pub fn new() -> Self {
        let folder = tempfile::tempdir().unwrap();
        let releases = Arc::new(FolderReleases {
            folder: folder.path().join("releases"),
            offer: Mutex::new(Offer {
                latest: release("1"),
                downloaded: Vec::new(),
                network: Network::Works,
            }),
        });
        let session = LauncherSession::new(
            Installation::new(
                folder.path().join("install"),
                Some(folder.path().join("ai_agents")),
            ),
            folder.path().join("PlanaLauncher.exe"),
            "1".parse().unwrap(),
            releases.clone(),
        );
        let engine = Self {
            folder,
            releases,
            session,
        };
        engine.add_pack(
            "program",
            &[("plana.exe", "program 1"), ("old.dll", "library")],
        );
        engine.add_pack(
            "content",
            &[("content/a.json", "a 1"), ("content/b.json", "b 1")],
        );
        engine
    }

    fn offer(&self) -> MutexGuard<'_, Offer> {
        self.releases.offer.lock().unwrap()
    }
    fn offer_release(&self, version: &str) {
        self.offer().latest = release(version);
    }

    pub fn add_pack(&self, name: &str, files: Files) {
        self.add_pack_after(name, files, None);
    }

    /// With the files of `earlier`, the same pack of an older release, that are not among `files`.
    fn add_pack_after(&self, name: &str, files: Files, earlier: Option<&ReleasePack>) {
        let latest = &mut self.offer().latest;
        let version = latest.version.clone().unwrap();
        let mut archive = tar::Builder::new(flate2::write::GzEncoder::new(
            Vec::new(),
            flate2::Compression::fast(),
        ));
        for (path, text) in files {
            let mut header = tar::Header::new_gnu();
            header.set_size(text.len() as u64);
            header.set_mode(0o755);
            archive
                .append_data(&mut header, path, text.as_bytes())
                .unwrap();
        }
        let bytes = archive.into_inner().unwrap().finish().unwrap();
        let mut earlier_archives = Vec::new();
        let mut old_files = Vec::new();
        if let Some(earlier) = earlier {
            earlier_archives.clone_from(&earlier.earlier_archives);
            earlier_archives.push(earlier.archive.clone());
            old_files.clone_from(&earlier.files);
            old_files.retain(|old| files.iter().all(|(path, _)| *path != old.path));
            for old in &mut old_files {
                old.earlier_archive
                    .get_or_insert(earlier.earlier_archives.len() as u32);
            }
        }
        let new_files = files.iter().map(|(path, text)| ReleaseFile {
            path: (*path).to_owned(),
            size: text.len() as u64,
            sha256: sha256_hex(text.as_bytes()),
            earlier_archive: None,
        });
        let file_name = format!("{name}{version}.tar.gz");
        fs::create_dir_all(&self.releases.folder).unwrap();
        fs::write(self.releases.folder.join(&file_name), &bytes).unwrap();
        latest.packs.push(ReleasePack {
            name: name.to_owned(),
            archive: ReleaseAsset {
                release_tag: format!("v{version}"),
                file_name,
                size: bytes.len() as u64,
                sha256: sha256_hex(&bytes),
            },
            earlier_archives,
            files: new_files.chain(old_files).collect(),
        });
    }

    #[cfg(unix)] // Only my_games.rs uses it.
    pub fn add_product(&self, name: &str, packs: &[&str]) {
        self.offer().latest.products.push(ReleaseProduct {
            name: name.to_owned(),
            display_name: name.to_owned(),
            description: String::new(),
            executable: "plana.exe".to_owned(),
            game: None,
            default_scene: String::new(),
            is_game: false,
            packs: packs.iter().map(|&pack| pack.to_owned()).collect(),
        });
    }

    /// Two levels of one game: they share its program.
    fn add_levels(&self) {
        for name in ["ui", "toon"] {
            self.offer().latest.products.push(ReleaseProduct {
                name: name.to_owned(),
                display_name: name.to_owned(),
                description: String::new(),
                executable: "game.exe".to_owned(),
                game: Some("show".to_owned()),
                default_scene: "game://a.scene.json".to_owned(),
                is_game: true,
                packs: vec!["game_program".to_owned(), name.to_owned()],
            });
            self.add_pack(name, &[(&format!("samples/{name}.json"), name)]);
        }
        self.add_pack("game_program", &[("game.exe", "game")]);
    }

    fn check(&mut self) {
        self.session.check_for_update();
        self.session.wait_until_idle();
    }
    pub fn update(&mut self) {
        self.session.update(None);
        self.session.wait_until_idle();
    }
    fn get(&mut self, product: &str) {
        self.session.update(Some(product.to_owned()));
        self.session.wait_until_idle();
    }
    fn remove(&mut self, product: &str) {
        self.session.remove_product(product.to_owned());
        self.session.wait_until_idle();
    }

    pub fn state(&self) -> LauncherState {
        self.session.state()
    }
    fn phase(&self) -> LauncherPhase {
        self.state().phase
    }
    fn installed_version(&self) -> Option<String> {
        self.state().installed_version().map(ToString::to_string)
    }
    fn failure_code(&self) -> Option<ErrorCode> {
        self.state().failure.map(|failure| failure.code)
    }
    fn downloaded(&self) -> Vec<String> {
        std::mem::take(&mut self.offer().downloaded)
    }

    fn put_file(&self, path: &str, text: &str) {
        put(
            &self.session.installation().engine_folder().join(path),
            text,
        );
    }
    fn file(&self, path: &str) -> Option<String> {
        fs::read_to_string(self.session.installation().engine_folder().join(path)).ok()
    }
    fn has_file(&self, path: &str) -> bool {
        self.file(path).is_some()
    }
    fn kept_changes(&self) -> Vec<String> {
        let mut texts = Vec::new();
        let mut folders = vec![self.session.installation().kept_changes_folder()];
        while let Some(folder) = folders.pop() {
            for entry in fs::read_dir(folder).into_iter().flatten() {
                let path = entry.unwrap().path();
                if path.is_dir() {
                    folders.push(path);
                } else {
                    texts.push(fs::read_to_string(path).unwrap());
                }
            }
        }
        texts.sort();
        texts
    }
}

#[test]
fn the_launcher_installs_the_newest_release() {
    let mut engine = Engine::new();
    engine.check();
    assert_eq!(engine.phase(), LauncherPhase::NotInstalled);

    engine.update();
    let state = engine.state();
    assert_eq!(state.failure, None);
    assert_eq!(state.phase, LauncherPhase::Ready);
    assert_eq!(engine.installed_version().as_deref(), Some("1"));
    assert_eq!(state.download.done_bytes, state.download.total_bytes);
    assert_eq!(engine.file("plana.exe").as_deref(), Some("program 1"));
    assert_eq!(engine.file("content/b.json").as_deref(), Some("b 1"));
    assert!(!engine.session.installation().download_folder().exists());
}

#[test]
fn an_update_downloads_only_the_packs_that_changed() {
    let mut engine = Engine::new();
    engine.update();
    engine.downloaded();

    let content = engine.offer().latest.packs[1].clone();
    engine.offer_release("2");
    engine.add_pack("program", &[("plana.exe", "program 2")]);
    engine.offer().latest.packs.push(content);
    engine.check();
    assert_eq!(engine.phase(), LauncherPhase::UpdateAvailable);

    engine.update();
    assert_eq!(engine.phase(), LauncherPhase::Ready);
    assert_eq!(engine.downloaded(), ["program2.tar.gz"]);
    assert_eq!(engine.file("plana.exe").as_deref(), Some("program 2"));
    assert!(!engine.has_file("old.dll"));
    assert_eq!(engine.kept_changes(), NONE);
}

/// Releases 1 to 3 of a pack; each later one changes one file.
fn offer_third_release(engine: &Engine) {
    for (version, path) in [("2", "content/a.json"), ("3", "content/b.json")] {
        let content = engine.offer().latest.find_pack("content").unwrap().clone();
        let program = engine.offer().latest.find_pack("program").unwrap().clone();
        engine.offer_release(version);
        engine.offer().latest.packs.push(program);
        let text = format!("{path} {version}");
        engine.add_pack_after("content", &[(path, &text)], Some(&content));
    }
}

#[test]
fn an_update_downloads_only_the_archives_with_files_that_changed() {
    let mut engine = Engine::new();
    engine.update();
    engine.downloaded();
    engine.put_file("content/b.json", "my b");
    offer_third_release(&engine);
    engine.update();
    let state = engine.state();
    assert_eq!(state.failure, None);
    assert_eq!(state.download.done_bytes, state.download.total_bytes);
    assert_eq!(engine.installed_version().as_deref(), Some("3"));
    assert_eq!(engine.downloaded(), ["content2.tar.gz", "content3.tar.gz"]);
    let text_of = |path| engine.file(path).unwrap();
    assert_eq!(text_of("content/a.json"), "content/a.json 2");
    assert_eq!(text_of("content/b.json"), "content/b.json 3");
    assert_eq!(engine.kept_changes(), ["my b"]);

    engine.put_file("content/a.json", "broken");
    engine.session.repair();
    engine.session.wait_until_idle();
    assert_eq!(engine.downloaded(), ["content2.tar.gz"]);
    assert_eq!(
        engine.file("content/a.json").as_deref(),
        Some("content/a.json 2")
    );
}

#[test]
fn a_first_installation_takes_every_file_from_the_archive_that_has_its_newest_version() {
    let mut engine = Engine::new();
    offer_third_release(&engine);
    let content = engine.offer().latest.packs[1].clone();
    let program = engine.offer().latest.packs[0].clone();
    engine.offer_release("4");
    engine.offer().latest.packs.push(program);
    engine.add_pack_after("content", &[("content/c.json", "c")], Some(&content));
    engine.update();
    // No file of the first archive is in use any more.
    let expected = [
        "program1.tar.gz",
        "content2.tar.gz",
        "content3.tar.gz",
        "content4.tar.gz",
    ];
    assert_eq!(engine.downloaded(), expected);
    let texts = ["a", "b", "c"].map(|name| engine.file(&format!("content/{name}.json")).unwrap());
    assert_eq!(texts, ["content/a.json 2", "content/b.json 3", "c"]);
}

#[test]
fn a_pack_that_only_lost_files_downloads_nothing() {
    let mut engine = Engine::new();
    engine.update();
    engine.downloaded();
    engine.offer().latest.version = Some("2".parse().unwrap());
    engine.offer().latest.packs[0].files.pop();
    engine.check();
    assert_eq!(engine.phase(), LauncherPhase::UpdateAvailable);
    engine.update();
    assert_eq!(engine.phase(), LauncherPhase::Ready);
    assert_eq!(engine.downloaded(), NONE);
    assert!(!engine.has_file("old.dll"));
}

#[test]
fn an_update_keeps_the_files_the_user_changed_or_added() {
    let mut engine = Engine::new();
    engine.update();
    engine.put_file("content/a.json", "my a");
    engine.put_file("content/b.json", "my b");
    engine.put_file("content/new.json", "my new scene");
    let agents = engine.folder.path().join("ai_agents/installed.json");
    put(&agents, "downloaded by the Editor");

    let program = engine.offer().latest.packs[0].clone();
    engine.offer_release("2");
    engine.offer().latest.packs.push(program);
    // b.json is no longer part of the engine.
    engine.add_pack("content", &[("content/a.json", "a 2")]);
    engine.update();

    assert_eq!(engine.state().kept_change_count, 2);
    assert_eq!(engine.kept_changes(), ["my a", "my b"]);
    assert_eq!(engine.file("content/a.json").as_deref(), Some("a 2"));
    assert!(agents.exists());
    assert!(engine.has_file("content/new.json"));
}

#[test]
fn an_update_drops_a_pack_the_release_no_longer_has() {
    let mut engine = Engine::new();
    engine.update();
    // The dropped pack's a.json moved to another pack, so it must stay.
    let program = engine.offer().latest.packs[0].clone();
    engine.offer_release("2");
    engine.offer().latest.packs.push(program);
    engine.add_pack("samples", &[("content/a.json", "a 1")]);
    engine.update();
    assert_eq!(engine.phase(), LauncherPhase::Ready);
    assert_eq!(engine.file("content/a.json").as_deref(), Some("a 1"));
    assert!(!engine.has_file("content/b.json"));
}

#[test]
fn a_product_opens_its_game_and_scene() {
    let engine = Engine::new();
    engine.add_levels();
    let products = engine.offer().latest.products.clone();
    let [editor, level] = [&products[0], &products[1]];
    assert_eq!(
        product_arguments(editor, ProductMode::Edit).join(" "),
        "--editor --scene engine://a.scene.json --maximized"
    );
    assert_eq!(
        product_arguments(level, ProductMode::Play).join(" "),
        "--game show --window --scene game://a.scene.json --maximized"
    );
}

#[test]
fn a_game_comes_when_the_user_asks_and_goes_when_the_user_removes_it() {
    let mut engine = Engine::new();
    engine.add_levels();
    engine.update();
    assert_eq!(engine.phase(), LauncherPhase::Ready);
    assert!(!engine.has_file("game.exe"));
    let started = engine.session.start_product("ui", ProductMode::Play);
    assert_eq!(started.unwrap_err().code, ErrorCode::NotFound);

    engine.get("ui");
    assert!(engine.has_file("game.exe"));
    assert!(engine.has_file("samples/ui.json"));
    assert!(!engine.has_file("samples/toon.json"));
    let context = PageContext {
        mode: PageMode::Launcher,
        install_folder: engine.folder.path(),
        free_bytes: 0,
        notice: None,
        unsupported_graphics: None,
        my_games: &[],
    };
    let page = page_json(&engine.state(), context);
    let products = &page["products"];
    assert_eq!(products[1]["is_removable"].as_bool(), Some(true));
    assert_eq!(products[2]["is_installed"].as_bool(), Some(false));
    let latest = engine.offer().latest.clone();
    let toon = latest.find_pack("toon").unwrap();
    let to_download = products[2]["download_bytes"].as_u64();
    assert_eq!(to_download, Some(toon.archive.size));

    engine.get("toon");
    engine.put_file("samples/ui.json", "my ui");
    engine.remove("ui");
    assert_eq!(engine.phase(), LauncherPhase::Ready);
    assert!(!engine.has_file("samples/ui.json"));
    assert_eq!(engine.kept_changes(), ["my ui"]);
    assert!(engine.has_file("game.exe"));
    engine.remove("toon");
    assert!(!engine.has_file("game.exe"));
    assert!(engine.has_file("plana.exe"));
}

#[test]
fn an_update_brings_the_chosen_games_only() {
    let mut engine = Engine::new();
    engine.add_levels();
    engine.get("ui");
    engine.offer_release("2");
    engine.add_pack("program", &[("plana.exe", "program 2")]);
    engine.add_levels();
    engine.update();
    assert_eq!(engine.installed_version().as_deref(), Some("2"));
    assert!(engine.has_file("samples/ui.json"));
    assert!(!engine.has_file("samples/toon.json"));
}

#[test]
fn an_engine_from_before_games_could_be_chosen_keeps_all_of_them() {
    // Before and after the pack that game.exe leaves.
    for is_game_first in [false, true] {
        let mut engine = Engine::new();
        engine.offer_release("1");
        let old = [("plana.exe", "program 1"), ("game.exe", "old game")];
        engine.add_pack("program", &old);
        engine.update();
        engine.offer_release("2");
        if is_game_first {
            engine.add_levels();
        }
        engine.add_pack("program", &[("plana.exe", "program 2")]);
        if !is_game_first {
            engine.add_levels();
        }
        engine.update();
        assert_eq!(engine.file("game.exe").as_deref(), Some("game"));
        assert!(engine.has_file("samples/ui.json"));
        assert!(engine.has_file("samples/toon.json"));
        assert_eq!(engine.kept_changes(), NONE);
    }
}

#[test]
fn a_stopped_download_continues_where_it_stopped() {
    let mut engine = Engine::new();
    engine.offer().network = Network::StopsHalfway;
    engine.update();
    assert_eq!(engine.phase(), LauncherPhase::NotInstalled);
    assert_eq!(engine.failure_code(), None);

    engine.offer().network = Network::Works;
    engine.update();
    let state = engine.state();
    assert_eq!(state.phase, LauncherPhase::Ready);
    assert_eq!(state.download.done_bytes, state.download.total_bytes);
}

#[test]
fn a_damaged_download_is_refused_and_downloaded_again() {
    let mut engine = Engine::new();
    engine.offer().network = Network::Damages;
    engine.update();
    assert_eq!(engine.failure_code(), Some(ErrorCode::InvalidData));
    assert_eq!(engine.phase(), LauncherPhase::NotInstalled);

    engine.offer().network = Network::Works;
    engine.update();
    assert_eq!(engine.phase(), LauncherPhase::Ready);
}

#[test]
fn a_broken_list_of_installed_files_is_told_and_not_taken_for_no_installation() {
    let mut engine = Engine::new();
    engine.update();
    assert_eq!(engine.failure_code(), None);
    let list = engine.session.installation().root().join("installed.json");
    put(&list, "{ half written");
    engine.check();
    let failure = engine.state().failure.unwrap();
    assert!(failure.message.contains("installed.json"), "{failure}");
}

#[test]
fn repair_brings_back_missing_files_and_keeps_changed_ones_aside() {
    let mut engine = Engine::new();
    engine.update();
    engine.downloaded();
    let engine_folder = engine.session.installation().engine_folder();
    fs::remove_file(engine_folder.join("content/b.json")).unwrap();
    engine.put_file("content/a.json", "my a");

    engine.session.repair();
    engine.session.wait_until_idle();
    assert_eq!(engine.phase(), LauncherPhase::Ready);
    assert_eq!(engine.downloaded(), ["content1.tar.gz"]);
    assert_eq!(engine.file("content/a.json").as_deref(), Some("a 1"));
    assert_eq!(engine.file("content/b.json").as_deref(), Some("b 1"));
    assert_eq!(engine.kept_changes(), ["my a"]);
}

#[test]
fn without_a_network_the_installed_engine_still_starts() {
    let mut engine = Engine::new();
    engine.update();
    engine.offer().network = Network::Offline;
    engine.check();
    assert_eq!(engine.phase(), LauncherPhase::Ready);
    assert!(engine.state().is_offline);
}

#[test]
fn a_check_replaces_an_older_launcher() {
    let mut engine = Engine::new();
    let program = engine.folder.path().join("PlanaLauncher.exe");
    put(&program, "old launcher");
    put(&engine.releases.folder.join("Setup.exe"), "new launcher");
    engine.offer().latest.launcher.size = 12;
    engine.offer().latest.launcher.sha256 = sha256_hex(b"new launcher");

    engine.check();
    assert!(engine.state().is_launcher_new);
    assert_eq!(fs::read_to_string(&program).unwrap(), "new launcher");
    let replaced = engine.folder.path().join("PlanaLauncher.exe.old");
    assert_eq!(fs::read_to_string(replaced).unwrap(), "old launcher");

    assert_eq!(engine.downloaded(), ["Setup.exe"]);
    engine.check();
    assert_eq!(engine.downloaded(), NONE);
}

#[test]
fn a_game_that_an_older_launcher_installed_opens() {
    let mut engine = Engine::new();
    engine.add_levels();
    let latest = engine.offer().latest.clone();
    for product in &mut engine.offer().latest.products {
        product.game = None; // Older launchers do not know this field.
    }
    engine.get("ui");
    engine.offer().latest = latest.clone();

    engine.check();
    let state = engine.state();
    assert_eq!(state.phase, LauncherPhase::Ready);
    let installed = state.installed.unwrap();
    assert_eq!(installed.products, latest.products);
    assert!(installed.find_pack("ui").is_some());
    assert!(installed.find_pack("toon").is_none());
    assert_eq!(engine.file("samples/ui.json").as_deref(), Some("ui"));
}

#[test]
fn a_launcher_refuses_a_release_older_than_itself_or_the_installed_engine() {
    let mut engine = Engine::new();
    let offer_version =
        |engine: &Engine, text: &str| engine.offer().latest.version = Some(text.parse().unwrap());
    offer_version(&engine, "0.9");
    engine.update();
    assert_eq!(engine.failure_code(), Some(ErrorCode::Unsupported));
    assert_eq!(engine.phase(), LauncherPhase::NotInstalled);

    offer_version(&engine, "3");
    engine.update();
    assert_eq!(engine.installed_version().as_deref(), Some("3"));

    let program = engine.folder.path().join("PlanaLauncher.exe");
    put(&program, "launcher 3");
    offer_version(&engine, "2");
    engine.downloaded();
    engine.check();
    assert_eq!(engine.failure_code(), Some(ErrorCode::Unsupported));
    engine.update();
    assert_eq!(engine.failure_code(), Some(ErrorCode::Unsupported));
    assert_eq!(engine.downloaded(), NONE);
    assert_eq!(fs::read_to_string(&program).unwrap(), "launcher 3");
    assert_eq!(engine.installed_version().as_deref(), Some("3"));
}

#[test]
fn the_launcher_of_an_empty_folder_has_nothing_installed() {
    let folder = tempfile::tempdir().unwrap();
    let session = LauncherSession::of_folder(folder.path().to_owned());
    assert_eq!(session.installation().root(), folder.path());
    assert_eq!(session.installation().read_installed(), Ok(None));
    assert_eq!(session.state().phase, LauncherPhase::NotInstalled);
}

#[test]
fn uninstalling_keeps_what_the_user_made() {
    let mut engine = Engine::new();
    engine.update();
    engine.put_file("content/a.json", "my a");
    engine.put_file("content/new.json", "my new scene");
    engine.put_file("shader_cache/a.spv", "made again when missing");
    let agents = engine.folder.path().join("ai_agents");
    put(
        &agents.join("codex-acp/1.0/index.js"),
        "downloaded by the Editor",
    );
    engine.session.uninstall();
    engine.session.wait_until_idle();
    assert_eq!(engine.phase(), LauncherPhase::Uninstalled);
    assert_eq!(engine.state().kept_change_count, 1);
    assert!(!engine.has_file("plana.exe"));
    let engine_folder = engine.session.installation().engine_folder();
    assert!(!engine_folder.join("shader_cache").exists());
    assert!(!agents.exists());
    assert!(engine.has_file("content/new.json"));
    assert_eq!(engine.kept_changes(), ["my a"]);
    assert_eq!(engine.session.installation().read_installed(), Ok(None));
}

#[cfg(unix)]
#[test]
fn an_update_waits_for_the_engine_to_close() {
    let mut engine = Engine::new();
    engine.update();
    let program = engine
        .session
        .installation()
        .engine_folder()
        .join("plana.exe");
    // Waits for its input. Not one of the coreutils: those may be one program that acts by the name it is run with.
    fs::copy("/bin/bash", &program).unwrap();
    let mut command = std::process::Command::new(&program);
    command.args(["-c", "read -r Line"]);
    let running = plana_platform::process::ChildProcess::start(command).unwrap();
    engine.session.refresh_engine_running();
    assert!(engine.state().is_engine_running);

    engine.offer().latest.version = Some("2".parse().unwrap());
    engine.add_pack("samples", &[("samples/a.json", "a")]);
    engine.update();
    assert_eq!(engine.failure_code(), Some(ErrorCode::Refused));
    assert_eq!(engine.installed_version().as_deref(), Some("1"));

    drop(running);
    engine.update();
    assert_eq!(engine.installed_version().as_deref(), Some("2"));
}

#[test]
fn the_installer_brings_the_launcher_and_nothing_else() {
    let mut engine = Engine::new();
    let program = engine.folder.path().join("PlanaLauncher.exe");
    put(&engine.releases.folder.join("Setup.exe"), "new launcher");
    engine.offer().latest.launcher.size = 12;
    engine.offer().latest.launcher.sha256 = sha256_hex(b"new launcher");
    engine.session.install_launcher();
    engine.session.wait_until_idle();
    let state = engine.state();
    assert_eq!(state.failure, None);
    assert!(state.is_launcher_new);
    assert_eq!(state.phase, LauncherPhase::NotInstalled);
    assert_eq!(state.download.done_bytes, state.download.total_bytes);
    assert_eq!(fs::read_to_string(&program).unwrap(), "new launcher");
    assert_eq!(engine.downloaded(), ["Setup.exe"]);
}

#[test]
fn an_installation_does_not_mix_with_files_of_the_user() {
    let mut engine = Engine::new();
    assert!(engine.session.installation().is_folder_ours());
    engine.update();
    let root = engine.session.installation().root().to_owned();
    put(&root.join("PlanaLauncher.exe.old"), "old launcher");
    assert!(engine.session.installation().is_folder_ours());
    put(&root.join("my notes.txt"), "mine");
    assert!(!engine.session.installation().is_folder_ours());
}
