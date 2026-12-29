use std::path::Path;
use std::process::Command;
use std::sync::Arc;

use plana_core::NamedEnum;
use plana_core::error::{Error, ErrorCode};
use plana_core::json::Json;
use plana_launcher::manifest::{ReleaseManifest, ReleasePack, ReleaseProduct};
use plana_launcher::my_games::MyGame;
use plana_launcher::page::{PageContext, PageMode, page_json};
use plana_launcher::session::{DownloadProgress, LauncherPhase, LauncherState};
use plana_platform::process::find_executable_on_path;

use crate::release;

const PAGE: &str = include_str!("../../ui/index.html");

fn insert_before(text: &mut String, place: &str, added: &str) {
    let position = text.find(place).expect(place);
    text.insert_str(position, added);
}

/// Opens the page in a browser, sends it the states and returns the report of `tests/page/probe.js`.
fn draw_page(browser: &Path, states: &Json) -> Json {
    let crate_folder = env!("CARGO_MANIFEST_DIR");
    let mut html = PAGE.to_owned();
    let base = format!("<base href=\"file://{crate_folder}/ui/\">");
    insert_before(&mut html, "<meta", &base);
    let probe = format!(
        "<script>const STATES = {};</script><script src=\"file://{crate_folder}/tests/page/probe.js\"></script>",
        states.to_compact_text()
    );
    insert_before(&mut html, "<script src=\"launcher.js\">", &probe);

    let folder = tempfile::tempdir().unwrap();
    let document = folder.path().join("page.html");
    std::fs::write(&document, html).unwrap();
    let profile = folder.path().join("profile");
    let finished = Command::new(browser)
        .args(["--headless", "--no-sandbox", "--disable-gpu"])
        .arg("--disable-background-networking")
        .arg(format!("--user-data-dir={}", profile.display()))
        .args(["--virtual-time-budget=5000", "--dump-dom"])
        .arg(format!("file://{}", document.display()))
        .output()
        .unwrap();
    let shown = String::from_utf8_lossy(&finished.stdout);
    let report = shown
        .split_once("<pre>")
        .and_then(|(_, rest)| rest.split_once("</pre>"));
    let Some((report, _)) = report else {
        panic!("{shown}\n{}", String::from_utf8_lossy(&finished.stderr));
    };
    Json::parse(report.as_bytes()).unwrap()
}

fn news(version: &str) -> Arc<ReleaseManifest> {
    let mut release = release(version);
    release.title = format!("News {version}");
    release.notes = vec!["first".to_owned(), "second".to_owned()];
    release.products[0].description = "Makes games".to_owned();
    release.products.push(ReleaseProduct {
        name: "showcase_ui".to_owned(),
        display_name: "UI".to_owned(),
        description: "Shows menus".to_owned(),
        is_game: true,
        packs: vec!["ui".to_owned()],
        ..release.products[0].clone()
    });
    release.packs.push(ReleasePack {
        name: "ui".to_owned(),
        archive: release.launcher.clone(),
        earlier_archives: Vec::new(),
        files: Vec::new(),
    });
    Arc::new(release)
}

/// The browser says what the page reads: a name that the program does not send shows as an empty place, not as an error.
#[test]
#[expect(clippy::too_many_lines)]
fn the_page_draws_every_state_of_the_installer_and_the_launcher() {
    let names = ["google-chrome", "chromium", "chromium-browser"];
    let Some(browser) = names.into_iter().find_map(find_executable_on_path) else {
        assert!(
            std::env::var_os("CI").is_none(),
            "GitHub's runners have Chrome"
        );
        println!("SKIP: no Chrome or Chromium on PATH");
        return;
    };
    let newest = Some(news("2"));
    let older = Some(news("1"));
    let in_phase = |phase| LauncherState {
        phase,
        is_offline: false,
        is_engine_running: false,
        is_launcher_new: false,
        latest: newest.clone(),
        installed: older.clone(),
        download: DownloadProgress::default(),
        kept_change_count: 0,
        made_package: None,
        failure: None,
    };
    let launcher = PageContext {
        mode: PageMode::Launcher,
        install_folder: Path::new("/engine"),
        free_bytes: 100,
        notice: None,
        unsupported_graphics: None,
        my_games: &[],
    };
    let installer = PageContext {
        mode: PageMode::Install,
        ..launcher
    };
    let uninstaller = PageContext {
        mode: PageMode::Uninstall,
        ..launcher
    };
    let ready = LauncherState {
        installed: newest.clone(),
        ..in_phase(LauncherPhase::Ready)
    };
    let not_installed = LauncherState {
        installed: None,
        ..in_phase(LauncherPhase::NotInstalled)
    };
    let first_check = LauncherState {
        latest: None,
        installed: None,
        ..in_phase(LauncherPhase::Checking)
    };
    let later_check = LauncherState {
        phase: LauncherPhase::Checking,
        latest: None,
        ..ready.clone()
    };
    let downloading = LauncherState {
        download: DownloadProgress {
            done_bytes: 1,
            total_bytes: 2,
            bytes_per_second: 1.0,
        },
        ..in_phase(LauncherPhase::Downloading)
    };
    let kept = LauncherState {
        kept_change_count: 1,
        ..ready.clone()
    };
    let running = LauncherState {
        is_engine_running: true,
        ..ready.clone()
    };
    let offline = LauncherState {
        is_offline: true,
        latest: None,
        failure: Some(Error::not_found("no network")),
        ..ready.clone()
    };
    let mut without_its_files = Arc::unwrap_or_clone(news("2"));
    without_its_files.products[0].packs = vec!["not here".to_owned()];
    let offline_without_product = LauncherState {
        installed: Some(Arc::new(without_its_files)),
        ..offline.clone()
    };
    let failed_offline = LauncherState {
        failure: Some(Error::new(ErrorCode::Internal, "damaged")),
        ..offline.clone()
    };
    let failed = LauncherState {
        failure: Some(Error::new(ErrorCode::Internal, "damaged")),
        ..ready.clone()
    };
    let noticed = PageContext {
        notice: Some("no such file"),
        ..launcher
    };
    let old_graphics = PageContext {
        unsupported_graphics: Some("GPU"),
        ..launcher
    };
    let my_games = [MyGame {
        folder: "/games/star".into(),
        name: "star".to_owned(),
        display_name: "별".to_owned(),
    }];
    let with_games = PageContext {
        my_games: &my_games,
        ..launcher
    };
    let mut shown = vec![
        (ready.clone(), launcher),
        (not_installed.clone(), installer),
        (first_check.clone(), installer),
        (first_check, launcher),
        (not_installed, launcher),
        (downloading.clone(), installer),
        (downloading, launcher),
        (kept, launcher),
        (running, launcher),
        (offline, launcher),
        (failed, launcher),
        (ready.clone(), noticed),
        (ready.clone(), old_graphics),
        (ready.clone(), with_games),
        (ready, uninstaller),
        (later_check, launcher),
        (offline_without_product, launcher),
        (failed_offline, launcher),
    ];
    let phases = LauncherPhase::ALL.iter().map(|(_, phase)| *phase);
    shown.extend(phases.map(|phase| (in_phase(phase), launcher)));

    let pages: Vec<Json> = shown
        .iter()
        .map(|(state, context)| page_json(state, *context))
        .collect();
    let report = draw_page(&browser, &Json::from(pages));
    assert_eq!(report["errors"], Json::array());
    assert_eq!(report["unknown_names"], Json::array());
    assert_eq!(report["actions"], Json::from(vec!["loaded", "drawn"]));

    let drawn = report["drawn"].elements();
    assert_eq!(drawn.len(), shown.len());
    let without_button = [
        LauncherPhase::Installing,
        LauncherPhase::Verifying,
        LauncherPhase::Removing,
        LauncherPhase::OpeningGame,
        LauncherPhase::PackagingGame,
        LauncherPhase::Uninstalling,
    ];
    for ((state, context), page) in shown.iter().zip(drawn) {
        let is_empty = page.str_or("main-button", "").is_empty();
        assert_eq!(
            is_empty,
            without_button.contains(&state.phase),
            "{context:?} {state:?}"
        );
    }
    assert_eq!(drawn[0]["product-title"], Json::from("Editor"));
    assert_eq!(drawn[0]["product-description"], Json::from("Makes games"));
    assert_eq!(drawn[0]["news-title"], Json::from("News 2"));
    assert_eq!(drawn[0]["game-list"], Json::from(""));
    assert_eq!(drawn[13]["game-list"], Json::from("별편집플레이패키징"));
    assert!(drawn[9].str_or("message", "").contains("설치된 버전"));
    for failed in [10, 17] {
        assert!(drawn[failed].str_or("message", "").contains("damaged"));
    }
    assert_eq!(drawn[1]["install-folder"], Json::from("/engine"));
    assert_eq!(drawn[1]["main-button"], Json::from("설치"));
    assert_eq!(drawn[3]["main-button"], Json::from("확인하는 중"));
    assert_eq!(drawn[15]["main-button"], Json::from("에디터 열기"));
    assert_eq!(drawn[16]["main-button"], Json::from("다시 시도"));
    let without_network = "서버에 연결하지 못했습니다. 인터넷 연결을 확인한 뒤 다시 시도해 주세요.";
    assert_eq!(drawn[16]["message"], Json::from(without_network));
}
