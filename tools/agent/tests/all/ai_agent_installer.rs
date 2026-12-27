//! Downloads of AI agents from an internet that is made for the test.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use plana_agent::ai_chat::installer::{AgentInstaller, AgentPackage, AgentRelease, AgentSource};
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::download::sha256_hex;
use tempfile::TempDir;

const PROGRAM: &str = "the agent's program";
const SCRIPT_PACKAGE: &str = "script package";
const NODE_FOLDER: &str = "https://nodejs.org/dist/latest-v24.x";

fn put(file: &Path, bytes: impl AsRef<[u8]>) {
    std::fs::create_dir_all(file.parent().unwrap()).unwrap();
    std::fs::write(file, bytes).unwrap();
}

/// "ready" has a program for Windows and Linux and else an npm package, "script" only the package.
fn registry(version: &str, sha256: &str) -> String {
    let platforms = [
        "windows-x86_64",
        "windows-aarch64",
        "linux-x86_64",
        "linux-aarch64",
    ];
    let platforms = platforms.map(|platform| {
        format!(
            r#""{platform}": {{"archive": "https://a.test/{version}/ready.exe", "cmd": "./ready.exe",
                "args": ["acp"], "sha256": "{sha256}"}}"#
        )
    });
    format!(
        r#"{{"version": "1.0.0", "agents": [
            {{"id": "ready", "version": "{version}", "distribution": {{
                "binary": {{{}}}, "npx": {{"package": "ready@{version}"}}}}}},
            {{"id": "script", "version": "{version}", "distribution": {{
                "npx": {{"package": "@team/script@{version}", "args": ["--acp"]}}}}}}
        ]}}"#,
        platforms.join(",")
    )
}

#[derive(Default)]
struct FakeInternet {
    files: Mutex<BTreeMap<String, Vec<u8>>>,
    npm_runs: Mutex<Vec<Vec<String>>>,
    hangs_downloading: AtomicBool,
}

impl FakeInternet {
    fn offer(&self, url: &str, bytes: impl Into<Vec<u8>>) {
        let mut files = self.files.lock().unwrap();
        files.insert(url.to_owned(), bytes.into());
    }
    fn offer_ready_program(&self, version: &str) {
        let registry = registry(version, &sha256_hex(PROGRAM.as_bytes()));
        self.offer(
            "https://cdn.agentclientprotocol.com/registry/v1/latest/registry.json",
            registry,
        );
        self.offer(&format!("https://a.test/{version}/ready.exe"), PROGRAM);
    }
    fn find(&self, url: &str) -> Result<Vec<u8>> {
        let files = self.files.lock().unwrap();
        let found = files.get(url).cloned();
        found.ok_or_else(|| Error::new(ErrorCode::NotFound, format!("no {url}")))
    }
}

impl AgentSource for FakeInternet {
    fn fetch_text(&self, url: &str, _: &AtomicBool) -> Result<String> {
        Ok(String::from_utf8(self.find(url)?).unwrap())
    }
    fn fetch_size_bytes(&self, url: &str) -> Result<u64> {
        Ok(self.find(url)?.len() as u64)
    }
    fn download(
        &self,
        url: &str,
        target: &Path,
        stop: &AtomicBool,
        on_bytes: &mut dyn FnMut(u64),
    ) -> Result<()> {
        let bytes = self.find(url)?;
        put(target, &bytes);
        on_bytes(bytes.len() as u64);
        while self.hangs_downloading.load(Ordering::Relaxed) && !stop.load(Ordering::Relaxed) {
            std::thread::sleep(Duration::from_millis(1));
        }
        if stop.load(Ordering::Relaxed) {
            return Err(Error::new(ErrorCode::Cancelled, "stopped"));
        }
        Ok(())
    }
    /// As npm.
    fn run(&self, command: Command, _: &AtomicBool, while_running: &mut dyn FnMut()) -> Result<()> {
        let folder = command.get_current_dir().unwrap();
        let arguments = command.get_args();
        let arguments: Vec<_> = arguments
            .map(|argument| argument.to_str().unwrap().to_owned())
            .collect();
        if arguments.iter().any(|text| text == "--package-lock-only") {
            let lock = r#"{"packages": {
                "": {},
                "node_modules/@team/script": {"resolved": "https://npm.test/script.tgz"},
                "node_modules/other-os": {"resolved": "https://npm.test/missing.tgz", "os": ["aix"]}
            }}"#;
            put(&folder.join("package-lock.json"), lock);
        } else {
            while_running();
            let package = folder.join("node_modules/@team/script");
            let manifest = r#"{"bin": {"script": "dist/index.js"}}"#;
            put(&package.join("package.json"), manifest);
            put(&package.join("dist/index.js"), "script");
        }
        self.npm_runs.lock().unwrap().push(arguments);
        Ok(())
    }
}

struct Computer {
    folder: TempDir,
    internet: Arc<FakeInternet>,
    installer: AgentInstaller,
}

impl Computer {
    fn new() -> Self {
        let folder = tempfile::tempdir().unwrap();
        let internet = Arc::new(FakeInternet::default());
        internet.offer_ready_program("1.0");
        internet.offer("https://npm.test/script.tgz", SCRIPT_PACKAGE);
        let installer = AgentInstaller::new(folder.path().join("ai agents"), internet.clone());
        Self {
            folder,
            internet,
            installer,
        }
    }
    fn agents(&self) -> PathBuf {
        self.folder.path().join("ai agents")
    }
    fn install(&mut self, agent: &str) -> Result<()> {
        self.installer.start(agent, &format!("Agent {agent}"));
        self.finish()
    }
    fn finish(&mut self) -> Result<()> {
        while self.installer.is_running() {
            std::thread::sleep(Duration::from_millis(1));
        }
        let result = self.installer.take_result().unwrap();
        assert_eq!(self.installer.take_result(), None);
        result
    }
}

#[test]
fn a_ready_program_is_preferred_to_an_npm_package() {
    let offered = registry("1.0", "AB");
    let ready = AgentRelease::find(&offered, "ready", "linux-x86_64").unwrap();
    assert_eq!(ready.arguments, ["acp"]);
    let program = AgentPackage::Ready {
        url: "https://a.test/1.0/ready.exe".to_owned(),
        sha256: "ab".to_owned(),
        program: "./ready.exe".to_owned(),
    };
    assert_eq!(ready.package, program);
    let elsewhere = AgentRelease::find(&offered, "ready", "macos-x86_64").unwrap();
    assert_eq!(elsewhere.package, AgentPackage::Npm("ready@1.0".to_owned()));

    let failure = |registry: &str, agent: &str| {
        AgentRelease::find(registry, agent, "linux-x86_64").unwrap_err()
    };
    assert_eq!(failure(&offered, "nobody").code, ErrorCode::NotFound);
    assert_eq!(failure("<html>", "ready").code, ErrorCode::InvalidData);
    assert_eq!(
        failure(&registry("1.0", ""), "ready").message,
        "the list of AI agents has no checksum for ready"
    );
}

#[test]
fn an_agent_is_downloaded_found_again_and_updated() {
    let mut computer = Computer::new();
    assert_eq!(computer.installer.find_installed("ready"), None);
    computer.install("ready").unwrap();
    let progress = computer.installer.progress();
    assert_eq!(progress.name, "Agent ready");
    assert_eq!(progress.downloaded_bytes, PROGRAM.len() as u64);
    assert_eq!(progress.total_bytes, Some(PROGRAM.len() as u64));

    let agents = computer.agents();
    computer.installer = AgentInstaller::new(agents.clone(), computer.internet.clone());
    let old = computer.installer.find_installed("ready").unwrap();
    assert_eq!(old.path, agents.join("ready/1.0/ready.exe"));
    assert_eq!(old.arguments, ["acp"]);
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt as _;
        let mode = std::fs::metadata(&old.path).unwrap().permissions().mode();
        assert_eq!(mode & 0o100, 0o100);
    }
    assert!(!agents.join("downloading").exists());

    computer.internet.offer_ready_program("1.1");
    computer.install("ready").unwrap();
    let new = computer.installer.find_installed("ready").unwrap();
    assert_eq!(new.path, agents.join("ready/1.1/ready.exe"));
    assert!(!agents.join("ready/1.0").exists());

    std::fs::remove_file(new.path).unwrap();
    assert_eq!(computer.installer.find_installed("ready"), None);
}

#[test]
fn a_damaged_or_stopped_download_leaves_no_agent() {
    let mut damaged = Computer::new();
    let url = "https://a.test/1.0/ready.exe";
    damaged.internet.offer(url, "something else");
    let error = damaged.install("ready").unwrap_err();
    assert!(error.message.contains("arrived damaged"), "{error}");

    let mut stopped = Computer::new();
    stopped
        .internet
        .hangs_downloading
        .store(true, Ordering::Relaxed);
    stopped.installer.start("ready", "Ready");
    assert!(stopped.installer.is_running());
    stopped.installer.cancel();
    assert_eq!(stopped.finish().unwrap_err().code, ErrorCode::Cancelled);

    for computer in [damaged, stopped] {
        assert_eq!(computer.installer.find_installed("ready"), None);
        assert!(!computer.agents().join("downloading").exists());
    }
}

#[test]
fn a_registry_cannot_write_outside_the_folder() {
    let mut computer = Computer::new();
    let outside = registry("1.0", &sha256_hex(PROGRAM.as_bytes()));
    let outside = outside.replace("./ready.exe", "../../../outside.exe");
    let url = "https://cdn.agentclientprotocol.com/registry/v1/latest/registry.json";
    computer.internet.offer(url, outside);
    let error = computer.install("ready").unwrap_err();
    assert!(error.message.contains("leaves its folder"), "{error}");
    assert!(!computer.folder.path().join("outside.exe").exists());
}

/// The archive as nodejs.org offers it, for both processors.
fn offer_node(internet: &FakeInternet) {
    let mut sums = String::new();
    for cpu in ["x64", "arm64"] {
        let name = format!("node-v24.1.0-linux-{cpu}");
        let gzip = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
        let mut archive = tar::Builder::new(gzip);
        for file in ["bin/node", "lib/node_modules/npm/bin/npm-cli.js"] {
            let mut header = tar::Header::new_gnu();
            header.set_size(4);
            header.set_mode(0o755);
            let path = format!("{name}/{file}");
            archive
                .append_data(&mut header, path, &b"file"[..])
                .unwrap();
        }
        let bytes = archive.into_inner().unwrap().finish().unwrap();
        sums += &format!("{}  {name}.tar.gz\n", sha256_hex(&bytes));
        internet.offer(&format!("{NODE_FOLDER}/{name}.tar.gz"), bytes);
    }
    internet.offer(&format!("{NODE_FOLDER}/SHASUMS256.txt"), sums);
}

#[cfg_attr(windows, ignore = "the archive is the one for Linux")]
#[test]
fn an_agent_that_is_an_npm_package_gets_a_node_of_its_own() {
    let mut computer = Computer::new();
    offer_node(&computer.internet);
    computer.install("script").unwrap();
    let agents = computer.agents();
    let program = computer.installer.find_installed("script").unwrap();
    assert!(program.path.starts_with(agents.join("node")));
    assert!(program.path.ends_with("bin/node"));
    let script = agents.join("script/1.0/node_modules/@team/script/dist/index.js");
    assert_eq!(program.arguments, [script.to_str().unwrap(), "--acp"]);
    let runs = computer.internet.npm_runs.lock().unwrap().clone();
    assert_eq!(runs.len(), 2);
    for run in runs {
        assert!(run.iter().any(|text| text == "--ignore-scripts"), "{run:?}");
    }
    let progress = computer.installer.progress();
    assert_eq!(progress.total_bytes, Some(SCRIPT_PACKAGE.len() as u64));

    // Node.js is there now, so it is not downloaded again.
    let sums = format!("{NODE_FOLDER}/SHASUMS256.txt");
    computer.internet.files.lock().unwrap().remove(&sums);
    computer.install("script").unwrap();
}
