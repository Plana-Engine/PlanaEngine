//! Packages a game: its executable and Data/ with the .pak and the licenses.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use memchr::memmem;

use crate::files::{self, cooked_path_of, list_cooked_paths, load_manifest, manifest_path_in};
use crate::used_assets::{GameFolders, find_used_engine_assets};
use plana_asset::named_assets::EDITOR_CONTENT_PREFIX;
use plana_asset::source_files::{is_only_read_cooked, is_only_read_cooked_in_engine};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_platform::disk::{path_text, read_file, read_json_file, write_file_atomic};
use plana_platform::known_games::find_project_file;
use plana_platform::pak::{PACKAGE_DATA_FOLDER_NAME, PakSource, write_pak};

pub struct GamePackageOptions<'a> {
    /// The folder of the game.
    pub game: &'a Path,
    pub engine_content: &'a Path,
    /// Made for the package: the program `plana_<name>`, `shaders/`, `licenses/`, and with compressed textures
    /// `content/cooked/` and `samples/<name>/content/cooked/`.
    pub build: &'a Path,
    pub output: &'a Path,
}

pub struct GamePackageSummary {
    pub pak_path: PathBuf,
    pub packed_file_count: usize,
}

/// Its folder may have another one.
fn read_game_name(game: &Path) -> Result<String> {
    let file = find_project_file(game)?;
    let project = read_json_file(&file)?;
    let name = project.get("name").and_then(Json::as_str);
    name.map(str::to_owned)
        .ok_or_else(|| Error::invalid(format!("{} has no 'name'", path_text(&file))))
}

fn is_empty(path: &Path) -> std::io::Result<bool> {
    if path.is_dir() {
        Ok(path.read_dir()?.next().is_none())
    } else {
        Ok(path.metadata()?.len() == 0)
    }
}

/// Without the files that the manifest does not list for the game: that folder also holds what older builds cooked.
fn cooked_files(
    alias: &str,
    folder: &Path,
    manifest: &Json,
    used_paths: &BTreeSet<String>,
) -> Result<PakSource> {
    let mut source = files::files_under(alias, folder, &[]);
    for (key, asset) in manifest["assets"].members() {
        let places = &mut source.placed_as;
        let place = places.entry(cooked_path_of(asset).to_owned());
        place.or_insert_with(|| key.clone());
    }
    let start = format!("{alias}://");
    for logical_path in source.list_files()?.into_keys() {
        let path = &logical_path[start.len()..];
        let is_of_no_asset = path == "cooked/asset_manifest.json"
            || path.starts_with("cooked/navigation/")
            || path.starts_with("cooked/levels/");
        if !is_of_no_asset && !used_paths.contains(path) {
            source.skip_files.insert(path.to_owned());
        }
    }
    Ok(source)
}

/// The engine's manifest without the assets that the package leaves out.
fn write_engine_manifest(
    to: &Path,
    mut manifest: Json,
    used_paths: &BTreeSet<String>,
) -> Result<()> {
    let of_the_editor = |key: &String| key.starts_with(EDITOR_CONTENT_PREFIX);
    let assets = manifest["assets"].members_mut();
    assets.retain(|key, asset| !of_the_editor(key) && used_paths.contains(cooked_path_of(asset)));
    let models = manifest["models"].members_mut();
    models.retain(|key, _| !of_the_editor(key));
    write_file_atomic(to, manifest.to_canonical_text().as_bytes())
}

/// Without the sources of cooked assets, which no game reads.
fn read_as_they_are(
    alias: &str,
    content: &Path,
    skip_folders: &[&str],
    is_only_read_cooked: fn(&str) -> bool,
) -> Result<PakSource> {
    let mut source = files::files_under(alias, content, skip_folders);
    let start = format!("{alias}://");
    for logical_path in source.list_files()?.into_keys() {
        let path = &logical_path[start.len()..];
        if is_only_read_cooked(path) {
            source.skip_files.insert(path.to_owned());
        }
    }
    Ok(source)
}

struct ThirdPartyNotice {
    title: String,
    file: PathBuf,
}

fn list_library_notices(folder: &Path) -> Result<Vec<ThirdPartyNotice>> {
    let files = files::files_under("licenses", folder, &[])
        .list_files()
        .unwrap_or_default();
    if files.is_empty() {
        return Err(Error::not_found(format!(
            "{} holds no library licenses",
            path_text(folder)
        )));
    }
    let title_of = |file: &Path| path_text(Path::new(file.file_stem().unwrap_or_default()));
    Ok(files
        .into_values()
        .map(|file| ThirdPartyNotice {
            title: title_of(&file),
            file,
        })
        .collect())
}

fn read_notice_text(file: &Path) -> Result<Vec<u8>> {
    let mut text = read_file(file).context("cannot read the license")?;
    if text.starts_with(b"\xEF\xBB\xBF") {
        text.drain(..3);
    }
    text.retain(|&letter| letter != b'\r');
    let end = text
        .iter()
        .rposition(|letter| !b" \n".contains(letter))
        .map_or(0, |last| last + 1);
    text.truncate(end);
    if text.is_empty() {
        return Err(Error::new(
            ErrorCode::IoFailed,
            format!("the license {} is empty", path_text(file)),
        ));
    }
    Ok(text)
}

fn write_third_party_notices(to: &Path, mut notices: Vec<ThirdPartyNotice>) -> Result<()> {
    notices.sort_by(|a, b| a.title.cmp(&b.title));
    let mut text =
        b"This software contains the third-party works listed here. Their licenses follow.\n\n"
            .to_vec();
    for notice in &notices {
        text.extend_from_slice(format!("- {}\n", notice.title).as_bytes());
    }
    let rule = "=".repeat(80);
    for notice in &notices {
        text.extend_from_slice(format!("\n{rule}\n{}\n{rule}\n\n", notice.title).as_bytes());
        text.extend_from_slice(&read_notice_text(&notice.file)?);
        text.push(b'\n');
    }
    write_file_atomic(to, &text)
}

#[expect(clippy::too_many_lines)]
pub fn package_game(options: &GamePackageOptions) -> Result<GamePackageSummary> {
    let (build, out) = (options.build, options.output);
    if out.exists() && !is_empty(out).unwrap_or(false) {
        let message = format!(
            "{} already holds files: package into a new or empty folder",
            path_text(out)
        );
        return Err(Error::refused(message));
    }
    let game_name = read_game_name(options.game)?;
    let executable = format!("plana_{game_name}{}", std::env::consts::EXE_SUFFIX);
    let game_content = options.game.join("content");
    let cooked_engine = build.join("content/cooked");
    let built_game_content = build.join("samples").join(&game_name).join("content");
    for needed in [
        build.join(&executable),
        build.join("shaders/cooked"),
        manifest_path_in(&cooked_engine),
        manifest_path_in(&built_game_content.join("cooked")),
    ] {
        if is_empty(&needed).unwrap_or(true) {
            return Err(Error::not_found(format!(
                "{} is missing: `plana --package` makes all that a package needs",
                path_text(&needed)
            )));
        }
    }
    let engine_assets = find_used_engine_assets(
        &GameFolders {
            engine_content: options.engine_content,
            cooked_engine: &cooked_engine,
            game: options.game,
        },
        &built_game_content.join("cooked"),
    )?;
    let game_manifest = load_manifest(&manifest_path_in(&built_game_content.join("cooked")))?;
    let game_assets = list_cooked_paths(&game_manifest);

    let mut engine_source = read_as_they_are(
        "engine",
        options.engine_content,
        &["local", "cooked", "editor"],
        is_only_read_cooked_in_engine,
    )?;
    let without_assets = engine_assets.files_without_assets.iter();
    let without_assets = without_assets.map(|file| file["engine://".len()..].to_owned());
    engine_source.skip_files.extend(without_assets);
    let engine_manifest = load_manifest(&manifest_path_in(&cooked_engine))?;
    let mut cooked_engine_source = cooked_files(
        "engine",
        &build.join("content"),
        &engine_manifest,
        &engine_assets.cooked_paths,
    )?;
    let packed_manifest = tempfile::tempdir()
        .map_err(|error| Error::new(ErrorCode::IoFailed, format!("temporary folder: {error}")))?;
    write_engine_manifest(
        &manifest_path_in(&packed_manifest.path().join("cooked")),
        engine_manifest,
        &engine_assets.cooked_paths,
    )?;
    let manifest_name = files::file_name_text(&manifest_path_in(&cooked_engine));
    let whole_manifest = format!("cooked/{manifest_name}");
    cooked_engine_source.skip_files.insert(whole_manifest);
    let sources = [
        files::files_under("shader", &build.join("shaders"), &[]),
        engine_source,
        cooked_engine_source,
        files::files_under("engine", packed_manifest.path(), &[]),
        read_as_they_are(
            "game",
            &game_content,
            &["local", "cooked"],
            is_only_read_cooked,
        )?,
        cooked_files("game", &built_game_content, &game_manifest, &game_assets)?,
    ];
    let mut notices = list_library_notices(&build.join("licenses"))?;
    let mut packed_file_count = 0;
    let mut unpacked_references = String::new();
    for source in &sources {
        for (logical_path, file) in source.list_files()? {
            packed_file_count += 1;
            if files::file_name_text(&file)
                .to_ascii_lowercase()
                .starts_with("license")
            {
                notices.push(ThirdPartyNotice {
                    title: logical_path.clone(),
                    file: file.clone(),
                });
            }
            if file.extension().is_none_or(|extension| extension != "json") {
                continue;
            }
            let text = read_file(&file)?;
            let unpacked = ["engine://local/", "game://local/", EDITOR_CONTENT_PREFIX];
            if unpacked
                .iter()
                .any(|start| memmem::find(&text, start.as_bytes()).is_some())
            {
                unpacked_references += "\n  ";
                unpacked_references += &logical_path;
            }
        }
    }
    if !unpacked_references.is_empty() {
        let message = format!(
            "these files name local-only content (engine://local/ or game://local/) or Editor content \
             ({EDITOR_CONTENT_PREFIX}), which a package may not hold:{unpacked_references}"
        );
        return Err(Error::refused(message));
    }

    let data = out.join(PACKAGE_DATA_FOLDER_NAME);
    let pak_path = data.join(format!("{game_name}.pak"));
    write_pak(&pak_path, &sources)?;
    write_third_party_notices(&data.join("ThirdPartyNotices.txt"), notices)?;
    let (from, to) = (build.join(&executable), out.join(&executable));
    if let Err(error) = std::fs::copy(&from, &to) {
        bail!(
            "cannot copy {} to {}: {error}",
            path_text(&from),
            path_text(&to)
        );
    }
    Ok(GamePackageSummary {
        pak_path,
        packed_file_count,
    })
}
