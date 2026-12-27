//! Packages a game: its executable and Data/ with the .pak and the licenses.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use memchr::memmem;

use crate::files::{self, cooked_path_of, load_manifest, manifest_path_in, path_text};
use crate::pak::{PACKAGE_DATA_FOLDER, PakSource, list_pak_files, write_pak_file};
use crate::used_assets::{EDITOR_CONTENT_PREFIX, GameFolders, find_used_engine_assets};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::reader::JsonObjectReader;

pub struct GamePackageRequest<'a> {
    pub bin_directory: &'a Path,
    pub game_name: &'a str,
    pub game_source_directory: &'a Path,
    pub output_directory: &'a Path,
}

pub struct GamePackageSummary {
    pub pak_path: PathBuf,
    pub packed_file_count: usize,
}

fn not_found(message: String) -> Error {
    Error::new(ErrorCode::NotFound, message)
}

fn is_empty(path: &Path) -> std::io::Result<bool> {
    if path.is_dir() {
        Ok(path.read_dir()?.next().is_none())
    } else {
        Ok(path.metadata()?.len() == 0)
    }
}

fn find_game_executable(bin: &Path, game_name: &str) -> Result<String> {
    let registry = bin.join("projects.json");
    let text = files::read_file(&registry)
        .map_err(|error| not_found(format!("{error}: is this the bin folder of a build?")))?;
    let root = Json::parse(&text).context(path_text(&registry))?;
    let mut reader = JsonObjectReader::allowing_unknown(&root, "projects.json");
    let mut found = None;
    reader.read_array("projects", |item| {
        let (mut name, mut executable) = (String::new(), String::new());
        item.read_required("name", &mut name);
        item.read_required("executable", &mut executable);
        if name == game_name && found.is_none() {
            found = Some(executable);
        }
    });
    reader.finish()?;
    found.ok_or_else(|| {
        not_found(format!(
            "{} lists no game '{game_name}'",
            path_text(&registry)
        ))
    })
}

/// Keeps out of the source the files in <content>/cooked that the used paths ("cooked/<file>") do not name. That folder
/// also holds what older builds cooked and the build's stamps.
fn skip_unused_cooked_files(
    source: &mut PakSource,
    content: &Path,
    used_paths: &BTreeSet<String>,
) -> Result<()> {
    let cooked = content.join("cooked");
    let manifest = manifest_path_in(&cooked);
    let files = list_pak_files(&PakSource {
        alias: "cooked",
        directory: cooked,
        ..PakSource::default()
    })?;
    let relative_to =
        |file: &Path, folder: &Path| path_text(file.strip_prefix(folder).unwrap_or(file));
    for file in files.values() {
        if *file != manifest && !used_paths.contains(&relative_to(file, content)) {
            source
                .skip_files
                .insert(relative_to(file, &source.directory));
        }
    }
    Ok(())
}

struct ThirdPartyNotice {
    title: String,
    file: PathBuf,
}

fn list_library_notices(folder: &Path) -> Result<Vec<ThirdPartyNotice>> {
    let source = PakSource {
        alias: "licenses",
        directory: folder.to_owned(),
        ..PakSource::default()
    };
    let files = list_pak_files(&source).unwrap_or_default();
    if files.is_empty() {
        return Err(not_found(format!(
            "{} holds no library licenses: make packages with scripts/dev/package_game.py",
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
    let mut text = files::read_file(file).context("cannot read the license")?;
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
    // The FreeType license asks for this sentence; every game draws its text with FreeType.
    let mut text = b"This software contains the third-party works listed here. Their licenses follow.\n\
        Portions of this software are based in part on the work of the FreeType Team (https://www.freetype.org).\n\n"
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
    std::fs::write(to, text).map_err(|_| {
        Error::new(
            ErrorCode::IoFailed,
            format!("cannot write {}", path_text(to)),
        )
    })
}

pub fn package_game(request: &GamePackageRequest) -> Result<GamePackageSummary> {
    let (bin, out) = (request.bin_directory, request.output_directory);
    if out.exists() && !is_empty(out).unwrap_or(false) {
        let message = format!(
            "{} already holds files: package into a new or empty folder",
            path_text(out)
        );
        return Err(Error::new(ErrorCode::Refused, message));
    }
    let executable = find_game_executable(bin, request.game_name)?;
    if !bin.join(&executable).is_file() {
        return Err(not_found(format!("{} has no {executable}", path_text(bin))));
    }
    let cooked_shaders = bin.join("shaders").join("cooked");
    if is_empty(&cooked_shaders).unwrap_or(true) {
        return Err(not_found(format!(
            "{} holds no shaders: make packages with scripts/dev/package_game.py",
            path_text(&cooked_shaders)
        )));
    }

    let engine_content = bin.join("content");
    let game_content = bin.join("games").join(request.game_name).join("content");
    for folder in [&engine_content.join("cooked"), &game_content] {
        if !folder.is_dir() {
            return Err(not_found(format!(
                "the content folder {} is missing: make packages with scripts/dev/package_game.py",
                path_text(folder)
            )));
        }
    }
    let engine_assets = find_used_engine_assets(&GameFolders {
        engine_content: engine_content.clone(),
        game_content: game_content.clone(),
        game_source: request.game_source_directory.to_owned(),
    })?;
    let game_manifest = load_manifest(&manifest_path_in(&game_content.join("cooked")))?;
    let game_assets: BTreeSet<String> = game_manifest
        .get("assets")
        .members()
        .values()
        .map(|asset| cooked_path_of(asset).to_owned())
        .collect();

    let source = |alias, directory: PathBuf, skip_folders| PakSource {
        alias,
        directory,
        skip_folders,
        skip_files: BTreeSet::new(),
    };
    let mut engine_source = source(
        "engine",
        engine_content.clone(),
        &["local", "cooked", "editor"],
    );
    let without_assets = engine_assets.files_without_assets.iter();
    engine_source.skip_files = without_assets
        .map(|file| file["engine://".len()..].to_owned())
        .collect();
    let mut cooked_source = source("cooked", engine_content.join("cooked"), &[]);
    let mut game_source = source("game", game_content.clone(), &["local"]);
    skip_unused_cooked_files(
        &mut cooked_source,
        &engine_content,
        &engine_assets.cooked_paths,
    )?;
    if game_content.join("cooked").is_dir() {
        skip_unused_cooked_files(&mut game_source, &game_content, &game_assets)?;
    }
    let sources = [
        source("shader", bin.join("shaders"), &[]),
        engine_source,
        cooked_source,
        game_source,
    ];
    let mut notices = list_library_notices(&bin.join("licenses"))?;
    let mut packed_file_count = 0;
    let mut unpacked_references = String::new();
    for source in &sources {
        for (logical_path, file) in list_pak_files(source)? {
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
            let text = files::read_file(&file)?;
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
        return Err(Error::new(ErrorCode::Refused, message));
    }

    let data = out.join(PACKAGE_DATA_FOLDER);
    let pak_path = data.join(format!("{}.pak", request.game_name));
    write_pak_file(&pak_path, &sources)?;
    write_third_party_notices(&data.join("ThirdPartyNotices.txt"), notices)?;
    let (from, to) = (bin.join(&executable), out.join(&executable));
    if std::fs::copy(&from, &to).is_err() {
        bail!("cannot copy {} to {}", path_text(&from), path_text(&to));
    }
    Ok(GamePackageSummary {
        pak_path,
        packed_file_count,
    })
}
