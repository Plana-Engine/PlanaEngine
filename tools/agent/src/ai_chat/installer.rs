//! Downloads the programs that connect the chat to an AI, from the public registry of the Agent Client Protocol, into
//! one folder; nothing else on the computer changes. An agent that is only an npm package gets a Node.js in the same
//! folder.
//!
//! ```text
//! <folder>/<agent id>/<version>/    one agent
//! <folder>/node/<version>/          Node.js
//! <folder>/<either>/installed.json  how to start it
//! ```

use std::path::{Component, Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use log::{info, warn};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::{
    ExclusiveFileLock, normalize, path_text, read_json_file, write_file_atomic,
};
use plana_platform::download::{
    download, fetch_size_bytes, fetch_text, sha256_hex_of_file, unpack_archive,
};
use plana_platform::process::run_to_end;

use super::agents::{AgentProgram, strings_of};

const REGISTRY_URL: &str = "https://cdn.agentclientprotocol.com/registry/v1/latest/registry.json";
/// The long-term support line; the folder always holds its newest release.
const NODE_FOLDER_URL: &str = "https://nodejs.org/dist/latest-v24.x";
const NODE_ID: &str = "node";

/// How npm and nodejs.org name this processor.
const NODE_CPU: &str = if cfg!(target_arch = "aarch64") {
    "arm64"
} else {
    "x64"
};

struct NodeNames {
    npm_os: &'static str,
    archive_os: &'static str,
    archive_ending: &'static str,
    program: &'static str,
    npm_script: &'static str,
}

const NODE: NodeNames = if cfg!(windows) {
    NodeNames {
        npm_os: "win32",
        archive_os: "win",
        archive_ending: ".zip",
        program: "node.exe",
        npm_script: "node_modules/npm/bin/npm-cli.js",
    }
} else {
    NodeNames {
        npm_os: "linux",
        archive_os: "linux",
        archive_ending: ".tar.gz",
        program: "bin/node",
        npm_script: "lib/node_modules/npm/bin/npm-cli.js",
    }
};

/// How the installer reaches the internet and runs npm; tests give their own. Called on the installer's thread.
pub trait AgentSource: Send + Sync {
    fn fetch_text(&self, url: &str, stop: &AtomicBool) -> Result<String>;
    fn fetch_size_bytes(&self, url: &str) -> Result<u64>;
    /// `on_bytes` gets the size of each piece as it arrives.
    fn download(
        &self,
        url: &str,
        target: &Path,
        stop: &AtomicBool,
        on_bytes: &mut dyn FnMut(u64),
    ) -> Result<()>;
    /// Runs a program to its end.
    fn run(
        &self,
        command: Command,
        stop: &AtomicBool,
        while_running: &mut dyn FnMut(),
    ) -> Result<()>;
}

pub struct Internet;

impl AgentSource for Internet {
    fn fetch_text(&self, url: &str, stop: &AtomicBool) -> Result<String> {
        fetch_text(url, stop)
    }
    fn fetch_size_bytes(&self, url: &str) -> Result<u64> {
        fetch_size_bytes(url)
    }
    fn download(
        &self,
        url: &str,
        target: &Path,
        stop: &AtomicBool,
        on_bytes: &mut dyn FnMut(u64),
    ) -> Result<()> {
        download(url, target, stop, on_bytes)
    }
    fn run(
        &self,
        command: Command,
        stop: &AtomicBool,
        while_running: &mut dyn FnMut(),
    ) -> Result<()> {
        run_to_end(command, stop, while_running)
    }
}

/// One agent as the registry offers it for one platform.
#[derive(Clone, Debug, PartialEq)]
pub struct AgentRelease {
    pub version: String,
    pub package: AgentPackage,
    pub arguments: Vec<String>,
}

#[derive(Clone, Debug, PartialEq)]
pub enum AgentPackage {
    /// An archive with the program, or the program itself.
    Ready {
        url: String,
        sha256: String,
        program: String,
    },
    /// Runs on Node.js: "@scope/name@1.2.3".
    Npm(String),
}

impl AgentRelease {
    /// `platform`: a key of the registry, such as "windows-x86_64".
    pub fn find(registry: &str, agent_id: &str, platform: &str) -> Result<Self> {
        let Some(registry) = Json::parse(registry.as_bytes())
            .ok()
            .filter(|registry| registry.get("agents").is_array())
        else {
            bail!("the list of AI agents cannot be read");
        };
        let missing = || {
            let message =
                format!("the list of AI agents has no {agent_id} for this computer ({platform})");
            Error::new(ErrorCode::NotFound, message)
        };
        let mut agents = registry.get("agents").elements().iter();
        let agent = agents
            .find(|agent| agent.get("id").as_str() == Some(agent_id))
            .ok_or_else(missing)?;
        let text = |object: &Json, key: &str| {
            let text = object.get(key).as_str().filter(|text| !text.is_empty());
            text.map(str::to_owned)
        };
        let distribution = agent.get("distribution");
        let binary = distribution.get("binary").get(platform);
        let npm = distribution.get("npx");
        let (package, arguments) = if binary.is_object() {
            let Some(sha256) = text(binary, "sha256") else {
                bail!("the list of AI agents has no checksum for {agent_id}");
            };
            let ready = AgentPackage::Ready {
                url: text(binary, "archive").ok_or_else(missing)?,
                sha256: sha256.to_ascii_lowercase(),
                program: text(binary, "cmd").unwrap_or_default(),
            };
            (ready, binary.get("args"))
        } else {
            let package = text(npm, "package").ok_or_else(missing)?;
            (AgentPackage::Npm(package), npm.get("args"))
        };
        Ok(Self {
            version: text(agent, "version").ok_or_else(missing)?,
            package,
            arguments: strings_of(arguments),
        })
    }
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct InstallProgress {
    /// What is being downloaded: "Codex" or the Node.js it runs on.
    pub name: String,
    pub downloaded_bytes: u64,
    /// `None` until it is known.
    pub total_bytes: Option<u64>,
}

impl InstallProgress {
    fn begin(name: &str) -> Self {
        Self {
            name: name.to_owned(),
            ..Self::default()
        }
    }
}

/// What installed.json keeps. The paths are relative to the installer's folder, so that the engine can be moved.
#[derive(Clone, Debug)]
struct Installed {
    version: String,
    program: String,
    /// Run by `program` when that is Node.js.
    script: Option<String>,
    arguments: Vec<String>,
}

pub struct AgentInstaller {
    shared: Arc<Shared>,
    worker: Option<JoinHandle<()>>,
}

struct Shared {
    folder: PathBuf,
    source: Arc<dyn AgentSource>,
    stop: AtomicBool,
    state: Mutex<State>,
}

#[derive(Default)]
struct State {
    is_running: bool,
    progress: InstallProgress,
    outcome: Option<Result<()>>,
}

impl AgentInstaller {
    pub fn new(folder: PathBuf, source: Arc<dyn AgentSource>) -> Self {
        Self {
            shared: Arc::new(Shared {
                folder,
                source,
                stop: AtomicBool::new(false),
                state: Mutex::default(),
            }),
            worker: None,
        }
    }

    /// `None` when the agent is not downloaded.
    pub fn find_installed(&self, agent_id: &str) -> Option<AgentProgram> {
        let folder = &self.shared.folder;
        let installed = self.shared.read_installed(agent_id)?;
        let script = installed
            .script
            .map(|script| path_text(&folder.join(script)));
        Some(AgentProgram {
            path: folder.join(installed.program),
            arguments: script.into_iter().chain(installed.arguments).collect(),
        })
    }

    /// Downloads the newest version in the background. Does nothing while a download runs.
    pub fn start(&mut self, agent_id: &str, display_name: &str) {
        {
            let mut state = self.shared.lock();
            if state.is_running {
                return;
            }
            *state = State {
                is_running: true,
                progress: InstallProgress::begin(display_name),
                ..State::default()
            };
        }
        self.join();
        self.shared.stop.store(false, Ordering::Relaxed);
        let shared = self.shared.clone();
        let (agent_id, display_name) = (agent_id.to_owned(), display_name.to_owned());
        self.worker = Some(std::thread::spawn(move || {
            let mut outcome = shared.install(&agent_id, &display_name);
            if outcome.is_err() && shared.stop.load(Ordering::Relaxed) {
                outcome = Err(Error::new(ErrorCode::Cancelled, "the download was stopped"));
            }
            let mut state = shared.lock();
            state.outcome = Some(outcome);
            state.is_running = false;
        }));
    }

    pub fn cancel(&self) {
        self.shared.stop.store(true, Ordering::Relaxed);
    }
    pub fn is_running(&self) -> bool {
        self.shared.lock().is_running
    }
    pub fn progress(&self) -> InstallProgress {
        self.shared.lock().progress.clone()
    }
    /// The outcome, once, when the download has ended. `Cancelled` after `cancel`.
    pub fn take_result(&self) -> Option<Result<()>> {
        self.shared.lock().outcome.take()
    }

    fn join(&mut self) {
        if let Some(worker) = self.worker.take() {
            _ = worker.join();
        }
    }
}

impl Drop for AgentInstaller {
    fn drop(&mut self) {
        self.cancel();
        self.join();
    }
}

impl Shared {
    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }
    fn begin_step(&self, name: &str) {
        self.lock().progress = InstallProgress::begin(name);
    }
    fn set_progress(&self, downloaded_bytes: u64, total_bytes: u64) {
        let mut state = self.lock();
        state.progress.downloaded_bytes = downloaded_bytes.min(total_bytes);
        state.progress.total_bytes = Some(total_bytes);
    }

    fn installed_file(&self, id: &str) -> PathBuf {
        self.folder.join(id).join("installed.json")
    }

    /// `None` also when files of it are missing.
    fn read_installed(&self, id: &str) -> Option<Installed> {
        let read = read_json_file(&self.installed_file(id));
        let json = read
            .inspect_err(|error| {
                if error.code != ErrorCode::NotFound {
                    warn!("The AI agent '{id}' counts as not installed: {error}");
                }
            })
            .ok()?;
        let text = |key| Some(json.get(key).as_str()?.to_owned());
        let installed = Installed {
            version: text("Version")?,
            program: text("Program")?,
            script: text("Script").filter(|script| !script.is_empty()),
            arguments: strings_of(json.get("Arguments")),
        };
        let exists = |path: &String| self.folder.join(path).is_file();
        let is_complete =
            exists(&installed.program) && installed.script.as_ref().is_none_or(exists);
        is_complete.then_some(installed)
    }

    /// Writes down what is complete, and deletes the other versions.
    fn finish(&self, id: &str, installed: &Installed) -> Result<()> {
        let json = json_object! {
            "Version": &installed.version,
            "Program": &installed.program,
            "Script": installed.script.clone().unwrap_or_default(),
            "Arguments": installed.arguments.clone(),
        };
        write_file_atomic(
            &self.installed_file(id),
            json.to_canonical_text().as_bytes(),
        )?;
        let entries = std::fs::read_dir(self.folder.join(id));
        for entry in entries.into_iter().flatten().flatten() {
            if entry.path().is_dir() && entry.file_name() != installed.version.as_str() {
                _ = std::fs::remove_dir_all(entry.path());
            }
        }
        Ok(())
    }

    fn install(&self, agent_id: &str, display_name: &str) -> Result<()> {
        let locked = ExclusiveFileLock::try_acquire(&self.folder.join("install.lock"));
        let _lock = locked.map_err(|error| match error.code {
            ErrorCode::Refused => Error::new(
                ErrorCode::Refused,
                "another Editor is downloading an AI right now; try again when it is done",
            ),
            _ => error,
        })?;
        let registry = self.source.fetch_text(REGISTRY_URL, &self.stop)?;
        let platform = format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH);
        let release = AgentRelease::find(&registry, agent_id, &platform)?;

        let work = self.folder.join("downloading");
        _ = std::fs::remove_dir_all(&work);
        let made = std::fs::create_dir_all(&work);
        made.map_err(|error| cannot_write(&work, &error))?;
        let inside = format!("{agent_id}/{}", release.version);
        let installed = match &release.package {
            AgentPackage::Ready {
                url,
                sha256,
                program,
            } => self
                .install_ready_program(url, sha256, program, &work, &inside)
                .map(|program| (program, None)),
            AgentPackage::Npm(package) => {
                self.install_npm_package(package, display_name, &work, &inside)
            }
        };
        _ = std::fs::remove_dir_all(&work);
        let (program, script) = installed?;
        let installed = Installed {
            version: release.version,
            program,
            script,
            arguments: release.arguments,
        };
        self.finish(agent_id, &installed)?;
        if self.read_installed(agent_id).is_none() {
            bail!("the downloaded {display_name} is incomplete");
        }
        let (version, folder) = (&installed.version, path_text(&self.folder));
        info!("Downloaded {agent_id} {version} into '{folder}'");
        Ok(())
    }

    fn install_ready_program(
        &self,
        url: &str,
        sha256: &str,
        program: &str,
        work: &Path,
        inside: &str,
    ) -> Result<String> {
        let target = self.folder.join(inside);
        let program = path_inside(program)?;
        self.download_program(url, sha256, &program, work, &target)?;
        Ok(path_text(&Path::new(inside).join(program)))
    }

    /// `target` becomes the unpacked archive, or gets the single program as `program`.
    fn download_program(
        &self,
        url: &str,
        sha256: &str,
        program: &Path,
        work: &Path,
        target: &Path,
    ) -> Result<()> {
        let file_name = url.rsplit('/').next().unwrap_or_default();
        // unpack_archive goes by the ending.
        let downloaded = work.join(path_inside(file_name)?);
        self.download_checked(url, sha256, &downloaded)?;
        let ends_with = |endings: &[&str]| endings.iter().any(|ending| file_name.ends_with(ending));
        if ends_with(&[".zip", ".tar.gz", ".tgz"]) {
            return unpack_archive(&downloaded, target, &self.stop);
        }
        if ends_with(&[".tar.bz2", ".tbz2", ".tar.xz"]) {
            bail!("{file_name} is packed in a way that the engine cannot unpack");
        }
        let file = target.join(program);
        let folder = file.parent().unwrap_or(target);
        std::fs::create_dir_all(folder)
            .and_then(|()| std::fs::rename(&downloaded, &file))
            .and_then(|()| make_executable(&file))
            .map_err(|error| cannot_write(&file, &error))
    }

    fn download_checked(&self, url: &str, sha256: &str, target: &Path) -> Result<()> {
        let total = self.source.fetch_size_bytes(url)?;
        let mut downloaded = 0;
        self.set_progress(downloaded, total);
        self.source
            .download(url, target, &self.stop, &mut |bytes| {
                downloaded += bytes;
                self.set_progress(downloaded, total);
            })?;
        if sha256_hex_of_file(target)? != sha256 {
            bail!("{url} arrived damaged; try again");
        }
        Ok(())
    }

    fn install_node(&self, work: &Path) -> Result<()> {
        self.begin_step("Node.js");
        let sums_url = format!("{NODE_FOLDER_URL}/SHASUMS256.txt");
        let sums = self.source.fetch_text(&sums_url, &self.stop)?;
        let (sha256, file_name) = find_node_archive(&sums)?;
        let name = file_name.trim_end_matches(NODE.archive_ending);
        let target = self.folder.join(NODE_ID).join(name);
        let url = format!("{NODE_FOLDER_URL}/{file_name}");
        self.download_program(&url, sha256, Path::new(""), work, &target)?;
        // The archive holds one folder, named like itself.
        let inside = format!("{NODE_ID}/{name}/{name}");
        let installed = Installed {
            version: name.to_owned(),
            program: format!("{inside}/{}", NODE.program),
            script: Some(format!("{inside}/{}", NODE.npm_script)),
            arguments: Vec::new(),
        };
        self.finish(NODE_ID, &installed)
    }

    /// Returns Node.js and the script of the package.
    fn install_npm_package(
        &self,
        package: &str,
        display_name: &str,
        work: &Path,
        inside: &str,
    ) -> Result<(String, Option<String>)> {
        if self.read_installed(NODE_ID).is_none() {
            self.install_node(work).context("Node.js")?;
        }
        let node = self.read_installed(NODE_ID);
        let Some((node, npm)) = node.and_then(|node| Some((node.program, node.script?))) else {
            bail!("the downloaded Node.js is incomplete");
        };
        self.begin_step(display_name);
        let target = self.folder.join(inside);
        std::fs::create_dir_all(&target).map_err(|error| cannot_write(&target, &error))?;
        let cache = work.join("npm");
        let run_npm = |arguments: &[&str], while_running: &mut dyn FnMut()| {
            let mut command = Command::new(self.folder.join(&node));
            command.arg(self.folder.join(&npm)).args(arguments);
            command.current_dir(&target);
            // A package may not run a script of its own while it is installed.
            command.args([
                "--ignore-scripts",
                "--no-audit",
                "--no-fund",
                "--no-update-notifier",
            ]);
            command.arg("--prefix").arg(&target);
            command.arg("--cache").arg(&cache);
            self.source.run(command, &self.stop, while_running)
        };
        run_npm(&["install", "--package-lock-only", package], &mut || ())?;
        let lock = read_json_file(&target.join("package-lock.json"))?;
        let mut total = 0;
        for url in list_locked_downloads(&lock) {
            total += self.source.fetch_size_bytes(url)?;
        }
        let before = folder_size_bytes(&cache);
        self.set_progress(0, total);
        let mut next_look = Instant::now();
        run_npm(&["ci"], &mut || {
            if Instant::now() >= next_look {
                next_look = Instant::now() + Duration::from_millis(250);
                let arrived = folder_size_bytes(&cache).saturating_sub(before);
                self.set_progress(arrived, total);
            }
        })?;

        let package_folder = format!("{inside}/node_modules/{}", package_name(package));
        let manifest = read_json_file(&self.folder.join(&package_folder).join("package.json"))?;
        // One script, or a map of command names to scripts, of which npx also takes the only one.
        let programs = manifest.get("bin");
        let program = programs.members().values().next().unwrap_or(programs);
        let script = path_inside(program.as_str().unwrap_or_default())?;
        let script = Path::new(&package_folder).join(script);
        Ok((node, Some(path_text(&script))))
    }
}

fn cannot_write(path: &Path, error: &std::io::Error) -> Error {
    let message = format!("cannot write '{}': {error}", path_text(path));
    Error::new(ErrorCode::IoFailed, message)
}

#[cfg(unix)]
fn make_executable(file: &Path) -> std::io::Result<()> {
    use std::os::unix::fs::PermissionsExt as _;
    let mut permissions = std::fs::metadata(file)?.permissions();
    permissions.set_mode(permissions.mode() | 0o100);
    std::fs::set_permissions(file, permissions)
}
/// Every file can be run on Windows.
#[cfg(not(unix))]
#[expect(clippy::unnecessary_wraps, reason = "as on the other systems")]
fn make_executable(_file: &Path) -> std::io::Result<()> {
    Ok(())
}

/// A path that the registry or a package gives, which must stay inside the folder it belongs to.
fn path_inside(relative: &str) -> Result<PathBuf> {
    let path = normalize(Path::new(relative));
    let mut parts = path.components().peekable();
    if parts.peek().is_none() || !parts.all(|part| matches!(part, Component::Normal(_))) {
        bail!("'{relative}' leaves its folder");
    }
    Ok(path)
}

fn folder_size_bytes(folder: &Path) -> u64 {
    // npm moves files while this looks.
    let entries = std::fs::read_dir(folder).into_iter().flatten().flatten();
    entries
        .map(|entry| match entry.file_type() {
            Ok(kind) if kind.is_dir() => folder_size_bytes(&entry.path()),
            _ => entry.metadata().map_or(0, |metadata| metadata.len()),
        })
        .sum()
}

/// "@scope/name@1.2.3" -> "@scope/name"
fn package_name(package: &str) -> &str {
    match package.rsplit_once('@') {
        Some((name, _)) if !name.is_empty() => name,
        _ => package,
    }
}

/// The SHA-256 and the name of this computer's archive in a SHASUMS256.txt, lines of "<sha256>  <file name>".
fn find_node_archive(sums: &str) -> Result<(&str, &str)> {
    let ending = format!("-{}-{NODE_CPU}{}", NODE.archive_os, NODE.archive_ending);
    let mut archives = sums.lines().filter_map(|line| line.split_once("  "));
    archives
        .find(|(_, name)| name.ends_with(&ending))
        .ok_or_else(|| {
            Error::new(
                ErrorCode::NotFound,
                "nodejs.org lists no Node.js for this computer",
            )
        })
}

/// The addresses in a package-lock.json that npm downloads on this computer.
fn list_locked_downloads(lock: &Json) -> impl Iterator<Item = &str> {
    let fits = |allowed: &Json, here: &str| {
        !allowed.is_array() || strings_of(allowed).iter().any(|name| name == here)
    };
    let packages = lock.get("packages").members().values();
    packages
        .filter(move |package| {
            fits(package.get("os"), NODE.npm_os) && fits(package.get("cpu"), NODE_CPU)
        })
        .filter_map(|package| package.get("resolved").as_str())
}
