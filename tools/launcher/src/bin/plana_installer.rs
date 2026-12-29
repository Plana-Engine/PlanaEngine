//! `PlanaEngineSetup.exe`: asks where, puts the launcher there and opens it. The launcher brings the engine.
#![cfg_attr(windows, windows_subsystem = "windows")]

#[cfg(windows)]
mod installer {
    use std::ops::ControlFlow;
    use std::path::{Path, PathBuf};
    use std::process::{Command, ExitCode};

    use plana_core::error::Result;
    use plana_core::json::Json;
    use plana_launcher::desktop::{
        default_install_folder, fallback_install_folder, find_install_folder, focus_open_window,
        free_bytes, make_private_folder, open_in_shell, register_install, show_error,
        take_libraries_from_the_system_only,
    };
    use plana_launcher::graphics_check::GraphicsCheck;
    use plana_launcher::page::{PageAction, PageContext, PageMode, page_json};
    use plana_launcher::session::{LAUNCHER_FILE_NAME, LauncherSession};
    use plana_launcher::window::{Program, show_or_explain};
    use plana_platform::process::launch;
    use tao::window::Window;

    struct Installer {
        session: LauncherSession,
        notice: Option<String>,
        graphics: GraphicsCheck,
        is_done: bool,
    }

    pub fn run() -> ExitCode {
        take_libraries_from_the_system_only();
        if focus_open_window() {
            return ExitCode::SUCCESS;
        }
        // An installed launcher does the rest, also repairs. Without its file the installation is made whole in place.
        let installed = find_install_folder();
        if let Some(folder) = &installed
            && open_launcher(folder, None).is_ok()
        {
            return ExitCode::SUCCESS;
        }
        let folder = installed
            .or_else(default_install_folder)
            .unwrap_or_else(fallback_install_folder);
        let mut installer = Installer {
            session: LauncherSession::of_folder(folder),
            notice: None,
            graphics: GraphicsCheck::default(),
            is_done: false,
        };
        installer.session.check_for_update();
        let shown = show_or_explain(&mut installer);
        if installer.is_done
            && let Err(error) = open_launcher(installer.folder(), Some("--install"))
        {
            show_error(&format!("런처를 시작하지 못했습니다: {error}"));
            return ExitCode::FAILURE;
        }
        shown
    }

    fn open_launcher(folder: &Path, argument: Option<&str>) -> Result<u32> {
        let mut command = Command::new(folder.join(LAUNCHER_FILE_NAME));
        command.args(argument);
        launch(command)
    }

    impl Installer {
        fn folder(&self) -> &Path {
            self.session.installation().root()
        }

        fn use_folder(&mut self, folder: PathBuf) {
            self.session = LauncherSession::of_folder(folder);
            self.session.check_for_update();
        }

        fn choose_folder(&mut self, window: &Window) {
            let dialog = rfd::FileDialog::new().set_parent(window);
            if let Some(chosen) = dialog.pick_folder() {
                self.notice = None;
                // Its own folder below the chosen one, so files that are already there never mix with the engine.
                self.use_folder(chosen.join("PlanaEngine"));
            }
        }

        fn install(&mut self) {
            self.notice = None;
            let folder = self.folder().to_owned();
            let is_ours = self.session.installation().is_folder_ours();
            let made = make_private_folder(&folder);
            if let Err(error) = &made {
                log::error!("{error}");
            }
            if is_ours && made.is_ok() {
                self.session.install_launcher();
                return;
            }
            let reason = if is_ours {
                "폴더를 만들 수 없습니다"
            } else {
                "이미 다른 파일이 있습니다"
            };
            let fallback = fallback_install_folder();
            let advice = if folder == fallback {
                "다른 위치를 골라 주세요."
            } else {
                self.use_folder(fallback);
                "설치 위치를 바꿨습니다. 그대로 설치하거나 다른 위치를 골라 주세요."
            };
            self.notice = Some(format!("{}: {reason}. {advice}", folder.display()));
        }
    }

    impl Program for Installer {
        fn tick(&mut self, _: &Window) -> ControlFlow<()> {
            if !self.session.state().is_launcher_new {
                return ControlFlow::Continue(());
            }
            match register_install(self.folder()) {
                Ok(()) => {
                    self.is_done = true;
                    ControlFlow::Break(())
                }
                Err(error) => {
                    self.use_folder(self.folder().to_owned());
                    self.notice = Some(format!("Windows에 등록하지 못했습니다: {error}"));
                    ControlFlow::Continue(())
                }
            }
        }

        fn page(&self) -> Json {
            let context = PageContext {
                mode: PageMode::Install,
                install_folder: self.folder(),
                free_bytes: free_bytes(self.folder()),
                notice: self.notice.as_deref(),
                unsupported_graphics: self.graphics.unsupported().map(|card| card.name.as_str()),
                my_games: &[],
            };
            page_json(&self.session.state(), context)
        }

        fn act(&mut self, action: PageAction, window: &Window) {
            match action {
                PageAction::Drawn => self.graphics.start(),
                PageAction::Install => self.install(),
                PageAction::Pause => self.session.pause(),
                PageAction::ChooseFolder => self.choose_folder(window),
                PageAction::UpdateDriver => {
                    if let Some(card) = self.graphics.unsupported() {
                        open_in_shell(card.driver_page);
                    }
                }
                action => log::error!("The installer cannot do {action:?}."),
            }
        }
    }
}

#[cfg(windows)]
fn main() -> std::process::ExitCode {
    installer::run()
}

#[cfg(not(windows))]
fn main() {
    eprintln!("The installer runs on Windows only.");
}
