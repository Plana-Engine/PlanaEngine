//! What the page in `ui/` is told and what it asks for. `tests/all/page.rs` compares the names with `launcher.js`.

use std::path::Path;

use plana_core::NamedEnum as _;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;

use crate::installation::{find_installed_product, list_chosen_products, list_missing_packs};
use crate::session::LauncherState;

/// Which screen the page shows.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PageMode {
    Install,
    Launcher,
    Uninstall,
}

impl PageMode {
    fn name(self) -> &'static str {
        match self {
            Self::Install => "install",
            Self::Launcher => "launcher",
            Self::Uninstall => "uninstall",
        }
    }
}

/// What only the program knows, beside the session's state.
#[derive(Clone, Copy, Debug)]
pub struct PageContext<'a> {
    pub mode: PageMode,
    pub install_folder: &'a Path,
    pub free_bytes: u64,
    /// What went wrong outside the session, as a sentence for the user.
    pub notice: Option<&'a str>,
    /// The name of the graphics card, when it cannot run the engine.
    pub unsupported_graphics: Option<&'a str>,
}

/// Leaves out the file lists.
pub fn page_json(state: &LauncherState, context: PageContext) -> Json {
    let installed = state.installed.as_deref();
    let latest = state.latest.as_deref();
    let version_text = |version: Option<_>| version.map(ToString::to_string).unwrap_or_default();
    let mut page = json_object! {
        "Phase": state.phase.name(),
        "IsOffline": state.is_offline,
        "IsEngineRunning": state.is_engine_running,
        "InstalledVersion": version_text(state.installed_version()),
        "LatestVersion": version_text(latest.and_then(|latest| latest.version.as_ref())),
        "DownloadedBytes": state.download.done_bytes,
        "DownloadBytes": state.download.total_bytes,
        "BytesPerSecond": state.download.bytes_per_second,
        "KeptChangeCount": state.kept_change_count,
        "Mode": context.mode.name(),
        "InstallFolder": context.install_folder.display().to_string(),
        "FreeBytes": context.free_bytes,
        "Notice": context.notice.unwrap_or_default(),
        "IsGraphicsUnsupported": context.unsupported_graphics.is_some(),
        "GraphicsAdapter": context.unsupported_graphics.unwrap_or_default(),
        "Products": Json::array(),
    };
    if let Some(failure) = &state.failure {
        page.set("ErrorCode", failure.code.name());
        page.set("ErrorMessage", &failure.message);
    }
    if latest.is_some() {
        let size = measure_update(state, None);
        page.set("UpdateDownloadBytes", size.download);
        page.set("UpdateDiskBytes", size.disk);
    }
    if let Some(newest) = latest.or(installed) {
        page.set("Title", &newest.title);
        page.set("ReleaseDate", &newest.release_date);
        page.set("Notes", newest.notes.clone());
        for product in &newest.products {
            let present = find_installed_product(installed, &product.name);
            let size = match present {
                Some(_) => UpdateSize::default(),
                None => measure_update(state, Some(&product.name)),
            };
            page.entry("Products").push(json_object! {
                "Name": &product.name,
                "DisplayName": &product.display_name,
                "Description": &product.description,
                "IsGame": product.is_game,
                "IsInstalled": present.is_some(),
                "IsRemovable": present.is_some_and(|present| !present.packs.is_empty()),
                "DownloadBytes": size.download,
                "DiskBytes": size.disk,
            });
        }
    }
    page
}

#[derive(Default)]
struct UpdateSize {
    download: u64,
    /// The archives stay until every pack is unpacked.
    disk: u64,
}

fn measure_update(state: &LauncherState, new_product: Option<&str>) -> UpdateSize {
    let Some(latest) = state.latest.as_deref() else {
        return UpdateSize::default();
    };
    let installed = state.installed.as_deref();
    let mut products = list_chosen_products(installed, latest);
    products.extend(new_product.map(str::to_owned));
    let missing = list_missing_packs(installed, latest, &products);
    let download = missing.iter().map(|pack| pack.archive.size).sum();
    let unpacked: u64 = missing
        .iter()
        .flat_map(|pack| &pack.files)
        .map(|file| file.size)
        .sum();
    UpdateSize {
        download,
        disk: download + unpacked,
    }
}

/// What the user clicked, or how far the page is.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum PageAction {
    /// The page can take its first state.
    Loaded,
    /// The first state is on screen.
    Drawn,
    Minimize,
    Close,
    Check,
    Install,
    Update,
    Get(String),
    Remove(String),
    Pause,
    Repair,
    Uninstall,
    Start(String),
    Edit(String),
    ChooseFolder,
    UpdateDriver,
    OpenFolder,
    OpenKeptChanges,
}

impl PageAction {
    pub fn parse(message: &str) -> Result<Self> {
        let message = Json::parse(message.as_bytes())?;
        let product = || message.str_or("Product", "").to_owned();
        Ok(match message.str_or("Action", "") {
            "loaded" => Self::Loaded,
            "drawn" => Self::Drawn,
            "minimize" => Self::Minimize,
            "close" => Self::Close,
            "check" => Self::Check,
            "install" => Self::Install,
            "update" => Self::Update,
            "get" => Self::Get(product()),
            "remove" => Self::Remove(product()),
            "pause" => Self::Pause,
            "repair" => Self::Repair,
            "uninstall" => Self::Uninstall,
            "start" => Self::Start(product()),
            "edit" => Self::Edit(product()),
            "choose_folder" => Self::ChooseFolder,
            "update_driver" => Self::UpdateDriver,
            "open_folder" => Self::OpenFolder,
            "open_kept_changes" => Self::OpenKeptChanges,
            unknown => return Err(Error::invalid(format!("the page asks for '{unknown}'"))),
        })
    }
}
