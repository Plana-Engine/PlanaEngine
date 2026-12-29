//! Checks, downloads and installs on a worker thread, one job at a time.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use plana_core::NamedEnum;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_platform::download::sha256_hex_of_file;
use plana_platform::file_system::ai_agents_folder;
use plana_platform::process::{WatchedProcess, hide_console};

use crate::installation::{
    Installation, MissingPack, find_installed_product, list_chosen_products, list_missing_packs,
    move_file,
};
use crate::manifest::{ReleaseAsset, ReleaseManifest, ReleaseProduct, Version};
use crate::my_games::{CODE_TOOLS, MyGame, package_folder, run_engine};
use crate::source::{GitHubReleases, ReleaseSource};

/// Installed launchers of every version find each other by this name.
pub const LAUNCHER_FILE_NAME: &str = "PlanaLauncher.exe";

/// In the engine's folder.
const ENGINE: &str = if cfg!(windows) { "plana.exe" } else { "plana" };

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum LauncherPhase {
    /// Asking for the newest release.
    Checking,
    /// No engine here yet.
    NotInstalled,
    UpdateAvailable,
    /// The installed engine can start; also when the newest release is unknown (`LauncherState::is_offline`).
    Ready,
    Downloading,
    Installing,
    /// Comparing every installed file with its release.
    Verifying,
    /// Deleting one product.
    Removing,
    /// Making or opening a game of the person's own.
    OpeningGame,
    PackagingGame,
    Uninstalling,
    Uninstalled,
}

impl LauncherPhase {
    pub fn is_busy(self) -> bool {
        match self {
            Self::NotInstalled | Self::UpdateAvailable | Self::Ready | Self::Uninstalled => false,
            Self::Checking
            | Self::Downloading
            | Self::Installing
            | Self::Verifying
            | Self::Removing
            | Self::OpeningGame
            | Self::PackagingGame
            | Self::Uninstalling => true,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct DownloadProgress {
    pub done_bytes: u64,
    pub total_bytes: u64,
    pub bytes_per_second: f64,
}

#[derive(Clone, Debug)]
pub struct LauncherState {
    pub phase: LauncherPhase,
    pub is_offline: bool,
    pub is_engine_running: bool,
    /// The launcher's file has just arrived: start it.
    pub is_launcher_new: bool,
    pub latest: Option<Arc<ReleaseManifest>>,
    pub installed: Option<Arc<ReleaseManifest>>,
    pub download: DownloadProgress,
    /// Files of the user that the last install or repair moved to `Installation::kept_changes_folder()`.
    pub kept_change_count: u32,
    /// The folder of the package that the last job made.
    pub made_package: Option<PathBuf>,
    /// Why the last job failed; the page has a sentence for each code.
    pub failure: Option<Error>,
}

impl LauncherState {
    /// `None` also while the first install is unfinished.
    pub fn installed_version(&self) -> Option<&Version> {
        self.installed.as_ref()?.version.as_ref()
    }

    fn settled_phase(&self) -> LauncherPhase {
        let installed = self.installed.as_deref();
        let Some(version) = self.installed_version() else {
            return LauncherPhase::NotInstalled;
        };
        let is_newest = self.latest.as_deref().is_none_or(|latest| {
            let chosen = list_chosen_products(installed, latest);
            latest.version.as_ref() == Some(version)
                && list_missing_packs(installed, latest, &chosen).is_empty()
        });
        if is_newest {
            LauncherPhase::Ready
        } else {
            LauncherPhase::UpdateAvailable
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ProductMode {
    Play,
    Edit,
}

impl ProductMode {
    fn option(self) -> &'static str {
        match self {
            Self::Edit => "--editor",
            Self::Play => "--window",
        }
    }
}

/// Every method but `wait_until_idle` returns at once.
pub struct LauncherSession {
    shared: Arc<Shared>,
    worker: Option<Worker>,
}

struct Worker {
    thread: JoinHandle<()>,
    stop: Arc<AtomicBool>,
}

struct Shared {
    installation: Installation,
    launcher_program: PathBuf,
    launcher_version: Version,
    source: Arc<dyn ReleaseSource>,
    state: Mutex<LauncherState>,
    /// The Editors and games that this launcher started.
    started: Mutex<Vec<WatchedProcess>>,
}

impl LauncherSession {
    /// `launcher_program`: the installed launcher, which a check replaces when the newest release has another one.
    /// `launcher_version`: the release this launcher came with; it refuses older ones.
    pub fn new(
        installation: Installation,
        launcher_program: PathBuf,
        launcher_version: Version,
        source: Arc<dyn ReleaseSource>,
    ) -> Self {
        let state = LauncherState {
            phase: LauncherPhase::NotInstalled,
            is_offline: false,
            is_engine_running: false,
            is_launcher_new: false,
            latest: None,
            installed: None,
            download: DownloadProgress::default(),
            kept_change_count: 0,
            made_package: None,
            failure: None,
        };
        let shared = Shared {
            installation,
            launcher_program,
            launcher_version,
            source,
            state: Mutex::new(state),
            started: Mutex::default(),
        };
        shared.settle(Ok(()));
        Self {
            shared: Arc::new(shared),
            worker: None,
        }
    }

    /// Of the engine in `folder`, with the releases on GitHub.
    pub fn of_folder(folder: PathBuf) -> Self {
        let program = folder.join(LAUNCHER_FILE_NAME);
        let version = option_env!("PLANA_RELEASE_VERSION").unwrap_or("0.0.0");
        let version = version.parse().expect("the build names a release");
        let source = Arc::new(GitHubReleases);
        Self::new(
            Installation::new(folder, ai_agents_folder()),
            program,
            version,
            source,
        )
    }

    pub fn installation(&self) -> &Installation {
        &self.shared.installation
    }
    pub fn state(&self) -> LauncherState {
        self.shared.state().clone()
    }

    /// Does nothing while another job runs.
    fn start_job(
        &mut self,
        phase: LauncherPhase,
        job: impl FnOnce(&Shared, &AtomicBool) -> Result<()> + Send + 'static,
    ) {
        {
            let mut state = self.shared.state();
            if state.phase.is_busy() {
                return;
            }
            state.phase = phase;
            state.failure = None;
            state.made_package = None;
            state.download = DownloadProgress::default();
            if phase != LauncherPhase::Checking {
                state.kept_change_count = 0;
            }
        }
        // The previous job has set its last state; only its thread may still be ending.
        self.wait_until_idle();
        let shared = self.shared.clone();
        let stop = Arc::new(AtomicBool::new(false));
        let stop_of_job = stop.clone();
        let thread = std::thread::spawn(move || shared.settle(job(&shared, &stop_of_job)));
        self.worker = Some(Worker { thread, stop });
    }

    pub fn wait_until_idle(&mut self) {
        if let Some(worker) = self.worker.take() {
            _ = worker.thread.join();
        }
    }

    pub fn check_for_update(&mut self) {
        self.start_job(LauncherPhase::Checking, |shared, stop| {
            let latest = shared.fetch_latest(stop)?;
            // An old launcher still installs and starts the engine, so failing to replace it stops nothing.
            if let Err(error) = shared.update_launcher(&latest.launcher, stop) {
                log::warn!("the launcher could not update itself: {error}");
            }
            shared.record_products_again(&latest)
        });
    }

    /// The installer's part: the launcher brings the rest.
    pub fn install_launcher(&mut self) {
        self.start_job(LauncherPhase::Downloading, |shared, stop| {
            let newest = &shared.fetch_latest(stop)?.launcher;
            shared.state().download.total_bytes = newest.size;
            shared.place_launcher(newest, stop)
        });
    }

    /// Installs or updates to the newest release: the products that are here, and `new_product`.
    pub fn update(&mut self, new_product: Option<String>) {
        self.start_job(LauncherPhase::Downloading, move |shared, stop| {
            shared.download_and_install(new_product.as_deref(), stop)
        });
    }

    /// Deletes the packs that no other installed product needs.
    pub fn remove_product(&mut self, name: String) {
        self.start_job(LauncherPhase::Removing, move |shared, _| {
            let installed = shared.state().installed.clone();
            let installed = installed.filter(|installed| {
                find_installed_product(Some(installed.as_ref()), &name).is_some()
            });
            let Some(installed) = installed else {
                let message = format!("'{name}' is not installed");
                return Err(Error::new(ErrorCode::Internal, message));
            };
            shared.refuse_while_running(Some(&installed))?;
            let mut remaining = list_chosen_products(Some(&installed), &installed);
            remaining.remove(&name);
            let kept_count = shared.installation.finish_update(&installed, &remaining)?;
            shared.state().kept_change_count = kept_count;
            Ok(())
        });
    }

    /// Finds changed and missing files and installs them again.
    pub fn repair(&mut self) {
        self.start_job(LauncherPhase::Verifying, |shared, stop| {
            if shared.installation.mark_damaged_files()? == 0 {
                return Ok(());
            }
            shared.state().phase = LauncherPhase::Downloading;
            shared.download_and_install(None, stop)
        });
    }

    pub fn uninstall(&mut self) {
        self.start_job(LauncherPhase::Uninstalling, |shared, _| {
            let installed = shared.state().installed.clone();
            shared.refuse_while_running(installed.as_deref())?;
            let kept_count = shared.installation.remove_installed_files()?;
            shared.state().kept_change_count = kept_count;
            Ok(())
        });
    }

    /// Stops a download; `update` continues it.
    pub fn pause(&self) {
        if let Some(worker) = &self.worker {
            worker.stop.store(true, Ordering::Relaxed);
        }
    }

    pub fn start_product(&self, name: &str, mode: ProductMode) -> Result<()> {
        let installed = self.shared.state().installed.clone();
        let Some(product) = find_installed_product(installed.as_deref(), name) else {
            let message = format!("'{name}' is not installed");
            return Err(Error::not_found(message));
        };
        let program = self
            .installation()
            .engine_folder()
            .join(&product.executable);
        let mut command = Command::new(program);
        command.args(product_arguments(product, mode));
        self.shared.start_engine(command)
    }

    /// Makes a game in a new folder, whose name is the game's too, and opens it in the Editor.
    pub fn make_game(&mut self, folder: PathBuf, display_name: String) {
        self.start_job(LauncherPhase::OpeningGame, move |shared, stop| {
            let mut command = shared.engine_command();
            command.arg("--new-game").arg(&folder);
            command.arg("--display-name").arg(display_name);
            run_engine(command, stop)?;
            shared.open_game(&folder, ProductMode::Edit, stop)
        });
    }

    pub fn open_game(&mut self, folder: PathBuf, mode: ProductMode) {
        self.start_job(LauncherPhase::OpeningGame, move |shared, stop| {
            shared.open_game(&folder, mode, stop)
        });
    }

    /// Makes the game's package in a new folder in the `chosen` one.
    pub fn package_game(&mut self, folder: PathBuf, chosen: PathBuf) {
        self.start_job(LauncherPhase::PackagingGame, move |shared, stop| {
            let game = shared.prepare_game(&folder, stop)?;
            shared.state().phase = LauncherPhase::PackagingGame;
            let package = package_folder(&chosen, &game);
            let mut command = shared.engine_command();
            command.arg("--game").arg(&game.folder);
            command.arg("--package").arg(&package);
            run_engine(command, stop)?;
            shared.state().made_package = Some(package);
            Ok(())
        });
    }

    /// Once for each package.
    pub fn take_made_package(&self) -> Option<PathBuf> {
        self.shared.state().made_package.take()
    }

    /// Notices the Editor and games starting and closing. Call about once a second. Says whether one that the launcher
    /// started has just failed, which is then the failure of the state.
    pub fn refresh_engine_running(&self) -> bool {
        let state = self.state();
        if state.phase.is_busy() {
            return false;
        }
        if let Some(installed) = state.installed {
            let is_running = self.installation().is_any_product_running(&installed);
            self.shared.state().is_engine_running = is_running;
        }
        self.shared.note_failed_engines()
    }
}

pub fn product_arguments(product: &ReleaseProduct, mode: ProductMode) -> Vec<&str> {
    let mut arguments = Vec::new();
    if let Some(game) = &product.game {
        arguments.extend(["--game", game]);
    }
    arguments.push(mode.option());
    arguments.extend(["--scene", &product.default_scene, "--maximized"]);
    arguments
}

impl Drop for LauncherSession {
    fn drop(&mut self) {
        self.pause();
        self.wait_until_idle();
    }
}

impl Shared {
    fn state(&self) -> MutexGuard<'_, LauncherState> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn engine_command(&self) -> Command {
        let mut command = Command::new(self.installation.engine_folder().join(ENGINE));
        hide_console(&mut command);
        command
    }

    fn start_engine(&self, mut command: Command) -> Result<()> {
        hide_console(&mut command);
        let engine = WatchedProcess::launch(command)?;
        self.started().push(engine);
        let mut state = self.state();
        state.is_engine_running = true;
        state.failure = None;
        Ok(())
    }
    fn started(&self) -> MutexGuard<'_, Vec<WatchedProcess>> {
        self.started.lock().unwrap_or_else(PoisonError::into_inner)
    }
    fn note_failed_engines(&self) -> bool {
        let mut failure = None;
        self.started().retain_mut(|engine| {
            let Some(end) = engine.poll_end() else {
                return true;
            };
            if end.exit_code != 0 {
                failure = Some(Error::new(ErrorCode::Internal, end.engine_error()));
            }
            false
        });
        let has_failed = failure.is_some();
        if has_failed {
            self.state().failure = failure;
        }
        has_failed
    }

    /// Brings the tools that build its code, when it has some and they are not here.
    fn prepare_game(&self, folder: &Path, stop: &AtomicBool) -> Result<MyGame> {
        let game = MyGame::read(folder)
            // Its text is what helps here, which the page shows for this code.
            .map_err(|error| Error::new(ErrorCode::Internal, error.message))?;
        let installed = self.installation.read_installed()?;
        let has_tools = find_installed_product(installed.as_ref(), CODE_TOOLS).is_some();
        if game.needs_code_tools() && !has_tools {
            self.state().phase = LauncherPhase::Downloading;
            self.download_and_install(Some(CODE_TOOLS), stop)?;
        }
        Ok(game)
    }

    fn open_game(&self, folder: &Path, mode: ProductMode, stop: &AtomicBool) -> Result<()> {
        let game = self.prepare_game(folder, stop)?;
        let mut command = self.engine_command();
        command.arg("--game").arg(&game.folder);
        command.args([mode.option(), "--maximized"]);
        self.start_engine(command)
    }

    /// Ends a job.
    fn settle(&self, outcome: Result<()>) {
        let installed = self.installation.read_installed();
        let mut state = self.state();
        state.download.bytes_per_second = 0.0;
        if state.phase == LauncherPhase::Uninstalling && outcome.is_ok() {
            state.phase = LauncherPhase::Uninstalled;
            return;
        }
        let (installed, list_failure) = match installed {
            Ok(installed) => (installed, None),
            Err(error) => (None, Some(error)),
        };
        state.installed = installed.map(Arc::new);
        // A stopped download is not a failure.
        let failure = outcome
            .err()
            .filter(|error| error.code != ErrorCode::Cancelled);
        state.failure = failure.or(list_failure);
        state.phase = state.settled_phase();
    }

    fn refuse_while_running(&self, installed: Option<&ReleaseManifest>) -> Result<()> {
        if installed.is_some_and(|installed| self.installation.is_any_product_running(installed)) {
            return Err(Error::refused("close the Editor and the games first"));
        }
        Ok(())
    }

    fn fetch_latest(&self, stop: &AtomicBool) -> Result<Arc<ReleaseManifest>> {
        let text = self.source.fetch_latest_manifest(stop);
        let is_unreachable = |error: &Error| error.code == ErrorCode::NotFound;
        self.state().is_offline = text.as_ref().is_err_and(is_unreachable);
        let latest = Arc::new(ReleaseManifest::parse(text?.as_bytes())?);
        // An old release stays signed: whoever offers it again would bring back what a newer one fixed.
        let mut state = self.state();
        let newest_here = state.installed_version().max(Some(&self.launcher_version));
        if let Some(newest_here) = newest_here.filter(|_| latest.version.as_ref() < newest_here) {
            let offered = latest.version.as_ref().map(ToString::to_string);
            let offered = offered.unwrap_or_default();
            return Err(Error::new(
                ErrorCode::Unsupported,
                format!("the offered release {offered} is older than {newest_here}, which is here"),
            ));
        }
        state.latest = Some(latest.clone());
        Ok(latest)
    }

    /// A launcher older than the installed release recorded its products without the fields it did not know.
    fn record_products_again(&self, latest: &ReleaseManifest) -> Result<()> {
        let installed = self.installation.read_installed()?;
        let is_incomplete = installed.as_ref().is_some_and(|installed| {
            installed.version == latest.version && installed.products != latest.products
        });
        let products = list_chosen_products(installed.as_ref(), latest);
        if is_incomplete && list_missing_packs(installed.as_ref(), latest, &products).is_empty() {
            self.installation.finish_update(latest, &products)?;
        }
        Ok(())
    }

    fn update_launcher(&self, newest: &ReleaseAsset, stop: &AtomicBool) -> Result<()> {
        let program = &self.launcher_program;
        if !program.exists() || sha256_hex_of_file(program)? == newest.sha256 {
            return Ok(());
        }
        self.place_launcher(newest, stop)
    }

    fn place_launcher(&self, newest: &ReleaseAsset, stop: &AtomicBool) -> Result<()> {
        let program = &self.launcher_program;
        let downloaded = self.download_asset(newest, stop, &mut SpeedMeter::new())?;
        // Windows lets a running program be renamed, not overwritten.
        let replaced = replaced_launcher_program(program);
        if program.exists() {
            move_file(program, &replaced)?;
        }
        move_file(&downloaded, program).inspect_err(|_| {
            _ = std::fs::rename(&replaced, program);
        })?;
        self.state().is_launcher_new = true;
        Ok(())
    }

    fn download_asset(
        &self,
        asset: &ReleaseAsset,
        stop: &AtomicBool,
        speed: &mut SpeedMeter,
    ) -> Result<PathBuf> {
        let folder = self.installation.download_folder();
        std::fs::create_dir_all(&folder)
            .map_err(|error| Error::new(ErrorCode::IoFailed, error.to_string()))
            .context("cannot create the download folder")?;
        // Named by content, so a partial file of an older release is never continued.
        let target = folder.join(&asset.sha256);
        let present = std::fs::metadata(&target).map_or(0, |metadata| metadata.len());
        self.state().download.done_bytes += present.min(asset.size);
        // A larger one is not this asset, which its hash tells.
        if present < asset.size {
            self.source.download(asset, &target, stop, &mut |bytes| {
                let mut state = self.state();
                state.download.done_bytes += bytes;
                if let Some(bytes_per_second) = speed.add(bytes) {
                    state.download.bytes_per_second = bytes_per_second;
                }
            })?;
        }
        if sha256_hex_of_file(&target)? != asset.sha256 {
            _ = std::fs::remove_file(&target);
            let message = format!("{} arrived damaged; try again", asset.file_name);
            return Err(Error::invalid(message));
        }
        Ok(target)
    }

    fn download_and_install(&self, new_product: Option<&str>, stop: &AtomicBool) -> Result<()> {
        let latest = self.fetch_latest(stop)?;
        let installed = self.installation.read_installed()?;
        let mut products = list_chosen_products(installed.as_ref(), &latest);
        if let Some(name) = new_product {
            if latest.find_product(name).is_none() {
                let message = format!("the newest release has no '{name}'");
                return Err(Error::new(ErrorCode::Internal, message));
            }
            products.insert(name.to_owned());
        }
        let missing = list_missing_packs(installed.as_ref(), &latest, &products);

        let assets = missing.iter().flat_map(MissingPack::archives);
        self.state().download.total_bytes = assets.map(|asset| asset.size).sum();
        // Every download first: the installed engine stays usable until all of the new one is here.
        let mut speed = SpeedMeter::new();
        let archives = missing
            .iter()
            .map(|pack| {
                let assets = pack.archives().into_iter();
                let downloads = assets.map(|asset| self.download_asset(asset, stop, &mut speed));
                downloads.collect::<Result<Vec<_>>>()
            })
            .collect::<Result<Vec<_>>>()?;

        self.refuse_while_running(installed.as_ref())?;
        self.state().phase = LauncherPhase::Installing;
        let mut kept_count = 0;
        for (pack, archives) in missing.iter().zip(&archives) {
            kept_count += self
                .installation
                .install_pack(&latest, pack, archives, stop)?;
        }
        kept_count += self.installation.finish_update(&latest, &products)?;
        self.state().kept_change_count = kept_count;
        Ok(())
    }
}

/// The launcher that a newer one took the place of.
pub fn replaced_launcher_program(program: &Path) -> PathBuf {
    program.with_added_extension("old")
}

struct SpeedMeter {
    since: Instant,
    bytes: u64,
}

impl SpeedMeter {
    const WINDOW: Duration = Duration::from_millis(800);

    fn new() -> Self {
        Self {
            since: Instant::now(),
            bytes: 0,
        }
    }

    /// Bytes per second, once for each `WINDOW`.
    fn add(&mut self, bytes: u64) -> Option<f64> {
        self.bytes += bytes;
        let elapsed = self.since.elapsed();
        if elapsed < Self::WINDOW {
            return None;
        }
        let speed = self.bytes as f64 / elapsed.as_secs_f64();
        *self = Self::new();
        Some(speed)
    }
}
