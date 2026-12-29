//! What the engine gives to the package of a game: of an installed engine the files beside the program, in a checkout
//! what is built from the sources as they are now.

use std::path::{Path, PathBuf};
use std::process::Command;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_platform::process::{executable_folder, run_and_log};
use plana_runtime::game_build::release_build;

use crate::game::find_samples_folder;
use crate::package::{missing, run_step};

pub(crate) struct EngineParts {
    /// The programs and the libraries.
    pub programs: PathBuf,
    pub content: PathBuf,
    pub shaders: PathBuf,
    pub licenses: PathBuf,
    /// Microsoft's C++ runtime, where it does not lie beside the programs.
    pub runtime: Option<PathBuf>,
}

/// The checkout that the program was built in.
pub(crate) fn find_checkout() -> Option<PathBuf> {
    let root = find_samples_folder()?.parent()?.to_owned();
    root.join("Cargo.lock").is_file().then_some(root)
}

impl EngineParts {
    pub fn installed() -> Result<Self> {
        let programs = executable_folder();
        let games = find_samples_folder().ok_or_else(|| missing("samples/"))?;
        Ok(Self {
            content: games.with_file_name("content"),
            shaders: programs.join("shaders"),
            licenses: programs.join("licenses"),
            programs,
            runtime: None,
        })
    }

    /// Never of the program that runs: it may be older than the sources, and a debug build.
    pub fn build(checkout: &Path) -> Result<Self> {
        let runtime = find_cpp_runtime()?;
        let licenses = checkout.join("target/package/library_licenses");
        list_licenses(checkout, &licenses)?;
        log::info!("Building the engine and its games");
        let built = run_and_log(release_build(checkout))?;
        if built.exit_code != 0 {
            let message = format!("the engine was not built:\n{}", built.cargo_error());
            return Err(Error::new(ErrorCode::InvalidData, message));
        }
        Ok(Self {
            programs: checkout.join("target/release"),
            content: checkout.join("engine/content"),
            shaders: checkout.join("engine/render/shaders"),
            licenses,
            runtime,
        })
    }
}

/// Of every library that the programs use, as a release of the engine lists them.
fn list_licenses(checkout: &Path, folder: &Path) -> Result<()> {
    std::fs::create_dir_all(folder)
        .map_err(|error| Error::new(ErrorCode::IoFailed, error.to_string()))?;
    let mut about = Command::new("cargo");
    about.current_dir(checkout);
    about.args(["about", "generate", "scripts/dev/licenses.hbs"]);
    about.args(["--workspace", "--fail", "--locked", "--output-file"]);
    about.arg(folder.join("libraries.txt"));
    run_step(about).context(
        "the licenses of the libraries were not listed (cargo install --locked --features cli cargo-about@0.9.3)",
    )
}

/// It comes with the C++ tools of Visual Studio, which also linked the engine.
#[cfg(windows)]
fn find_cpp_runtime() -> Result<Option<PathBuf>> {
    let compiler = find_msvc_tools::find_tool(std::env::consts::ARCH, "cl.exe");
    let compiler = compiler.as_ref().map(find_msvc_tools::Tool::path);
    let mut folders = compiler.into_iter().flat_map(Path::ancestors);
    let redistributable = folders.find_map(|folder| {
        let versions = folder.join("Redist/MSVC");
        versions.is_dir().then_some(versions)
    });
    let folders_in = |folder: PathBuf| {
        let entries = std::fs::read_dir(folder).into_iter().flatten().flatten();
        entries.map(|entry| entry.path())
    };
    let runtimes = redistributable
        .into_iter()
        .flat_map(folders_in)
        .flat_map(|version| folders_in(version.join("x64")))
        .filter(|folder| folder.join("vcruntime140.dll").is_file());
    let newest = runtimes.max();
    newest.map(Some).ok_or_else(|| {
        let message = "the C++ runtime for other PCs (Redist/MSVC) is not in Visual Studio; add it in its installer";
        Error::new(ErrorCode::NotFound, message)
    })
}

#[cfg(not(windows))]
#[expect(clippy::unnecessary_wraps, reason = "Windows can lack it")]
fn find_cpp_runtime() -> Result<Option<PathBuf>> {
    Ok(None)
}
