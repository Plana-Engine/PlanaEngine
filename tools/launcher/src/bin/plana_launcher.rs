//! `PlanaLauncher.exe` in the installation: installs, updates, starts and removes the engine.
#![cfg_attr(windows, windows_subsystem = "windows")]

#[cfg(windows)]
mod launcher {
    use std::ops::ControlFlow;
    use std::path::{Path, PathBuf};
    use std::process::{Command, ExitCode};
    use std::sync::Arc;

    use plana_core::json::Json;
    use plana_launcher::desktop::{
        delete_launcher_after_exit, find_install_folder, focus_open_window, free_bytes,
        list_version_and_size, open_in_shell, show_error, take_libraries_from_the_system_only,
        unregister_install,
    };
    use plana_launcher::graphics_check::GraphicsCheck;
    use plana_launcher::manifest::{ReleaseManifest, ReleasePack};
    use plana_launcher::my_games::{MyGame, list_my_games};
    use plana_launcher::page::{PageAction, PageContext, PageMode, page_json};
    use plana_launcher::session::{
        LAUNCHER_FILE_NAME, LauncherPhase, LauncherSession, LauncherState, ProductMode,
        replaced_launcher_program,
    };
    use plana_launcher::window::{Program, show_or_explain};
    use plana_platform::disk::real_path;
    use plana_platform::known_games::default_list_file;
    use plana_platform::process::{executable_folder, launch};
    use tao::window::Window;

    const TICKS_PER_ENGINE_CHECK: u32 = 10;

    struct Launcher {
        mode: PageMode,
        session: LauncherSession,
        notice: Option<String>,
        graphics: GraphicsCheck,
        my_games: Vec<MyGame>,
        tick_count: u32,
        /// What Windows' list of installed apps shows.
        listed: Option<Arc<ReleaseManifest>>,
        after_closing: Option<AfterClosing>,
    }

    #[derive(Clone, Copy, PartialEq)]
    enum AfterClosing {
        StartNewLauncher,
        DeleteLauncher,
    }

    pub fn run() -> ExitCode {
        take_libraries_from_the_system_only();
        if focus_open_window() {
            return ExitCode::SUCCESS;
        }
        let folder = executable_folder();
        if find_install_folder().is_none_or(|installed| real_path(&installed) != real_path(&folder))
        {
            show_error(
                "설치된 런처가 아닙니다. 프라나 엔진 설치 파일로 설치한 뒤 바로 가기로 실행해 주세요.",
            );
            return ExitCode::FAILURE;
        }
        let launcher = folder.join(LAUNCHER_FILE_NAME);
        _ = std::fs::remove_file(replaced_launcher_program(&launcher));

        let has_argument = |name| std::env::args().any(|argument| argument == name);
        let mut program = Launcher {
            mode: PageMode::Launcher,
            session: LauncherSession::of_folder(folder.clone()),
            notice: None,
            graphics: GraphicsCheck::default(),
            my_games: read_my_games(),
            tick_count: 0,
            listed: None,
            after_closing: None,
        };
        if has_argument("--uninstall") {
            program.mode = PageMode::Uninstall;
        } else if has_argument("--install") {
            program.session.update(None);
        } else {
            program.session.check_for_update();
        }
        let shown = show_or_explain(&mut program);
        // The window is closed by now: a starting launcher that finds one would only bring it to the front.
        match program.after_closing {
            Some(AfterClosing::StartNewLauncher) if launch(Command::new(launcher)).is_err() => {
                show_error(
                    "새 버전의 런처를 시작하지 못했습니다. 바탕 화면의 바로 가기로 다시 실행해 주세요.",
                );
                return ExitCode::FAILURE;
            }
            Some(AfterClosing::DeleteLauncher) => delete_launcher_after_exit(&folder),
            _ => {}
        }
        shown
    }

    fn read_my_games() -> Vec<MyGame> {
        default_list_file().map_or_else(Vec::new, |file| list_my_games(&file))
    }

    fn choose_folder(title: &str, window: &Window) -> Option<PathBuf> {
        let dialog = rfd::FileDialog::new().set_title(title);
        dialog.set_parent(window).pick_folder()
    }

    impl Launcher {
        fn folder(&self) -> &Path {
            self.session.installation().root()
        }

        fn list_what_is_installed(&mut self, state: &LauncherState) {
            let is_settled = matches!(
                state.phase,
                LauncherPhase::Ready | LauncherPhase::UpdateAvailable
            );
            let (Some(installed), Some(version)) = (&state.installed, state.installed_version())
            else {
                return;
            };
            let is_listed = |listed: &Arc<_>| Arc::ptr_eq(listed, installed);
            if is_settled && !self.listed.as_ref().is_some_and(is_listed) {
                let bytes = installed.packs.iter().map(ReleasePack::unpacked_size).sum();
                // Only for show: without it the engine works all the same.
                _ = list_version_and_size(&version.to_string(), bytes);
                self.listed = Some(installed.clone());
            }
        }

        fn start(&mut self, product: &str, mode: ProductMode, window: &Window) {
            let started = self.session.start_product(product, mode);
            if started.is_ok() {
                window.set_minimized(true);
            }
            self.notice = started
                .err()
                .map(|error| format!("시작하지 못했습니다: {error}"));
        }
    }

    impl Program for Launcher {
        fn tick(&mut self, window: &Window) -> ControlFlow<()> {
            self.tick_count += 1;
            if self.tick_count.is_multiple_of(TICKS_PER_ENGINE_CHECK) {
                if self.session.refresh_engine_running() {
                    window.set_minimized(false);
                }
                self.my_games = read_my_games();
            }
            if let Some(package) = self.session.take_made_package() {
                open_in_shell(package.as_path());
            }
            let state = self.session.state();
            self.list_what_is_installed(&state);
            // The new one opens a window, which must not cover what the person started meanwhile.
            if state.is_launcher_new
                && state.phase != LauncherPhase::Checking
                && !state.is_engine_running
            {
                self.after_closing = Some(AfterClosing::StartNewLauncher);
                return ControlFlow::Break(());
            }
            if state.phase == LauncherPhase::Uninstalled && self.after_closing.is_none() {
                unregister_install();
                self.after_closing = Some(AfterClosing::DeleteLauncher);
            }
            ControlFlow::Continue(())
        }

        fn page(&self) -> Json {
            let context = PageContext {
                mode: self.mode,
                install_folder: self.folder(),
                free_bytes: free_bytes(self.folder()),
                notice: self.notice.as_deref(),
                unsupported_graphics: self.graphics.unsupported().map(|card| card.name.as_str()),
                my_games: &self.my_games,
            };
            page_json(&self.session.state(), context)
        }

        fn act(&mut self, action: PageAction, window: &Window) {
            match action {
                PageAction::Drawn if self.mode == PageMode::Launcher => self.graphics.start(),
                PageAction::Drawn => {}
                PageAction::Check => self.session.check_for_update(),
                PageAction::Update => self.session.update(None),
                PageAction::Get(product) => self.session.update(Some(product)),
                PageAction::Remove(product) => self.session.remove_product(product),
                PageAction::Pause => self.session.pause(),
                PageAction::Repair => self.session.repair(),
                PageAction::Uninstall => self.session.uninstall(),
                PageAction::Start(product) => self.start(&product, ProductMode::Play, window),
                PageAction::Edit(product) => self.start(&product, ProductMode::Edit, window),
                PageAction::MakeGame(name, display_name) => {
                    if let Some(chosen) = choose_folder("새 게임 폴더를 만들 위치", window)
                    {
                        self.session.make_game(chosen.join(name), display_name);
                    }
                }
                PageAction::ChooseGame => {
                    if let Some(game) = choose_folder("게임 폴더 고르기", window) {
                        self.session.open_game(game, ProductMode::Edit);
                    }
                }
                PageAction::EditGame(game) => self.session.open_game(game, ProductMode::Edit),
                PageAction::PlayGame(game) => self.session.open_game(game, ProductMode::Play),
                PageAction::PackageGame(game) => {
                    if let Some(chosen) = choose_folder("패키지를 넣을 위치", window) {
                        self.session.package_game(game, chosen);
                    }
                }
                PageAction::OpenFolder => open_in_shell(self.folder()),
                PageAction::OpenKeptChanges => {
                    open_in_shell(self.session.installation().kept_changes_folder().as_path());
                }
                PageAction::UpdateDriver => {
                    if let Some(card) = self.graphics.unsupported() {
                        open_in_shell(card.driver_page);
                    }
                }
                action => log::error!("The launcher cannot do {action:?}."),
            }
        }
    }
}

#[cfg(windows)]
fn main() -> std::process::ExitCode {
    launcher::run()
}

#[cfg(not(windows))]
fn main() {
    eprintln!("The launcher runs on Windows only.");
}
