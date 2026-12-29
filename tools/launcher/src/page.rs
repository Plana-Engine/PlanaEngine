//! What the page in `ui/` is told and what it asks for. `tests/all/page_in_browser.rs` has the page draw it.

use std::path::{Path, PathBuf};

use plana_core::NamedEnum;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::path_text;

use crate::installation::{
    MissingPack, find_installed_product, list_chosen_products, list_missing_packs,
};
use crate::manifest::Version;
use crate::my_games::{CODE_TOOLS, MyGame};
use crate::session::LauncherState;

/// Which screen the page shows.
#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
#[named_enum(snake_case)]
pub enum PageMode {
    Install,
    Launcher,
    Uninstall,
}

/// What only the program knows, beside the session's state.
#[derive(Clone, Copy, Debug)]
pub struct PageContext<'a> {
    pub mode: PageMode,
    pub install_folder: &'a Path,
    pub free_bytes: u64,
    /// What went wrong outside the session, as a sentence for the user.
    pub notice: Option<&'a str>,
    /// The name of the graphics card when it cannot run the engine; empty when Windows does not tell it.
    pub unsupported_graphics: Option<&'a str>,
    pub my_games: &'a [MyGame],
}

/// Leaves out the file lists.
pub fn page_json(state: &LauncherState, context: PageContext) -> Json {
    let installed = state.installed.as_deref();
    let latest = state.latest.as_deref();
    let version_text = |version: Option<&Version>| version.map(ToString::to_string);
    let mut page = json_object! {
        "phase": state.phase.name(),
        "is_offline": state.is_offline,
        "is_engine_running": state.is_engine_running,
        "installed_version": version_text(state.installed_version()),
        "latest_version": version_text(latest.and_then(|latest| latest.version.as_ref())),
        "downloaded_bytes": state.download.done_bytes,
        "download_bytes": state.download.total_bytes,
        "bytes_per_second": state.download.bytes_per_second,
        "kept_change_count": state.kept_change_count,
        "mode": context.mode.name(),
        "install_folder": context.install_folder.display().to_string(),
        "free_bytes": context.free_bytes,
        "notice": context.notice,
        "unsupported_graphics": context.unsupported_graphics,
        "products": Json::array(),
        "my_games": Json::array(),
    };
    for game in context.my_games {
        page["my_games"].push(json_object! {
            "folder": path_text(&game.folder),
            "display_name": &game.display_name,
        });
    }
    if let Some(failure) = &state.failure {
        page.set("error_code", failure.code.name());
        page.set("error_message", &failure.message);
    }
    if latest.is_some() {
        let size = measure_update(state, None);
        page.set("update_download_bytes", size.download);
        page.set("update_disk_bytes", size.disk);
    }
    if let Some(newest) = latest.or(installed) {
        page.set("title", &newest.title);
        page.set("release_date", &newest.release_date);
        page.set("notes", newest.notes.clone());
        // The code tools come by themselves with a game that needs them.
        let shown = newest.products.iter();
        for product in shown.filter(|product| product.name != CODE_TOOLS) {
            let present = find_installed_product(installed, &product.name);
            let size = match present {
                Some(_) => UpdateSize::default(),
                None => measure_update(state, Some(&product.name)),
            };
            page["products"].push(json_object! {
                "name": &product.name,
                "display_name": &product.display_name,
                "description": &product.description,
                "is_game": product.is_game,
                "is_installed": present.is_some(),
                "is_removable": present.is_some_and(|present| !present.packs.is_empty()),
                "download_bytes": size.download,
                "disk_bytes": size.disk,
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
    let archives = missing.iter().flat_map(MissingPack::archives);
    let download = archives.map(|archive| archive.size).sum();
    let unpacked: u64 = missing
        .iter()
        .map(|missing| missing.pack.unpacked_size())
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
    /// Name and display name
    MakeGame(String, String),
    ChooseGame,
    EditGame(PathBuf),
    PlayGame(PathBuf),
    PackageGame(PathBuf),
    ChooseFolder,
    UpdateDriver,
    OpenFolder,
    OpenKeptChanges,
}

impl PageAction {
    pub fn parse(message: &str) -> Result<Self> {
        let message = Json::parse(message.as_bytes())?;
        let text = |key: &str| {
            let text = message.get(key).and_then(Json::as_str).map(str::to_owned);
            text.ok_or_else(|| Error::invalid(format!("the page sends no {key}")))
        };
        let product = || text("product");
        let game = || text("folder").map(PathBuf::from);
        Ok(match message.str_or("action", "") {
            "loaded" => Self::Loaded,
            "drawn" => Self::Drawn,
            "minimize" => Self::Minimize,
            "close" => Self::Close,
            "check" => Self::Check,
            "install" => Self::Install,
            "update" => Self::Update,
            "get" => Self::Get(product()?),
            "remove" => Self::Remove(product()?),
            "pause" => Self::Pause,
            "repair" => Self::Repair,
            "uninstall" => Self::Uninstall,
            "start" => Self::Start(product()?),
            "edit" => Self::Edit(product()?),
            "make_game" => Self::MakeGame(text("name")?, text("display_name")?),
            "choose_game" => Self::ChooseGame,
            "edit_game" => Self::EditGame(game()?),
            "play_game" => Self::PlayGame(game()?),
            "package_game" => Self::PackageGame(game()?),
            "choose_folder" => Self::ChooseFolder,
            "update_driver" => Self::UpdateDriver,
            "open_folder" => Self::OpenFolder,
            "open_kept_changes" => Self::OpenKeptChanges,
            unknown => return Err(Error::invalid(format!("the page asks for '{unknown}'"))),
        })
    }
}
