//! Brings a file from the computer into the open game: copied, cooked, loaded, and a model given a prefab.

use std::path::{Component, Path, PathBuf};
use std::time::Duration;

use log::{error, info, warn};
use plana_asset::manifest::{CookedModel, is_asset_of_source};
use plana_asset::source_files::{
    MODEL_EXTENSIONS, SIDECAR_SUFFIX, is_cooked_game_file, list_gltf_files, lower_extension,
};
use plana_core::asset_path::{PREFAB_SUFFIX, PrefabPath};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::is_file_name_character;
use plana_platform::disk::{
    ExclusiveFileLock, cooked_lock_file, path_text, read_file, read_json_file, write_file_atomic,
};
use plana_platform::file_system::FileSystem;
use plana_runtime::asset_cooking::{CookProcess, find_cooker};
use plana_runtime::config::GAME_MANIFEST;
use plana_runtime::runtime::Runtime;
use plana_world::scene::SCHEMA_VERSION;

const GAME: &str = "game://";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImportKind {
    Model,
    Image,
    Sound,
    Video,
}

impl ImportKind {
    pub const ALL: [Self; 4] = [Self::Model, Self::Image, Self::Sound, Self::Video];

    pub fn name(self) -> &'static str {
        match self {
            Self::Model => "model",
            Self::Image => "image",
            Self::Sound => "sound",
            Self::Video => "video",
        }
    }

    pub fn extensions(self) -> &'static [&'static str] {
        match self {
            Self::Model => &MODEL_EXTENSIONS,
            Self::Image => &[".png", ".jpg", ".jpeg", ".tga", ".hdr", ".ies"],
            Self::Sound => &[".wav", ".mp3", ".flac"],
            Self::Video => &[".mp4", ".mov", ".webm", ".mkv"],
        }
    }

    /// The folders of the game's content that can hold it; the first one is the usual place.
    pub fn folders(self) -> &'static [&'static str] {
        match self {
            Self::Model => &["models"],
            Self::Image => &["materials", "ui", "particles", "skies", "lights"],
            Self::Sound => &["audio", "music"],
            Self::Video => &["videos"],
        }
    }

    /// `None` for a file that is not imported, which `explain_refused` tells more of.
    pub fn of_file(source: &Path) -> Option<Self> {
        Self::of_extension(&lower_extension(source))
    }
    pub fn of_extension(extension: &str) -> Option<Self> {
        let is_known = |kind: &Self| {
            let mut known = kind.extensions().iter();
            known.any(|known| known.eq_ignore_ascii_case(extension))
        };
        Self::ALL.into_iter().find(is_known)
    }
}

pub fn explain_refused(extension: &str) -> String {
    let hint = match extension.to_ascii_lowercase().as_str() {
        ".obj" | ".blend" | ".dae" => {
            " Export it from Blender (or your DCC tool) as glTF Binary (.glb)."
        }
        ".ogg" => " The runtime does not play OGG files; convert it to WAV, MP3 or FLAC.",
        ".pmx" | ".vmd" => " Convert PMX models with scripts/content/convert_pmx_to_gltf.py first.",
        _ => "",
    };
    let taken = ImportKind::ALL.map(|kind| {
        let extensions = kind.extensions().join("/");
        format!("{}s {extensions}", kind.name())
    });
    let shown = if extension.is_empty() {
        "(no extension)"
    } else {
        extension
    };
    format!(
        "'{shown}' files are not imported; these are: {}.{hint}",
        taken.join(", ")
    )
}

/// Where a file goes when the person names no place: `game://models/my_rock` for "My Rock.glb".
pub fn default_target(source: &Path, kind: ImportKind) -> String {
    let stem = source.file_stem().unwrap_or_default().to_string_lossy();
    let mut name = String::new();
    for letter in stem.to_lowercase().chars() {
        if is_file_name_character(letter) && letter != '_' {
            name.push(letter);
        } else if !name.is_empty() && !name.ends_with('_') {
            name.push('_');
        }
    }
    let name = match name.trim_end_matches('_') {
        "" => "imported",
        name => name,
    };
    let folder = match lower_extension(source).as_str() {
        ".hdr" => "skies",
        ".ies" => "lights",
        _ => kind.folders()[0],
    };
    format!("{GAME}{folder}/{name}")
}

fn check_target(target: &str, kind: ImportKind) -> Result<()> {
    let folders = kind.folders();
    let refuse = |why: &str| {
        bail!(
            "target '{target}' {why}: give 'game://<folder>/<name>' without an extension, the folder one of {} for {} \
             files and the name of lower-case letters, digits, '_' and '-'",
            folders.join(", "),
            kind.name()
        )
    };
    let Some(inside) = target.strip_prefix(GAME) else {
        return refuse("is not a game:// path");
    };
    let Some((folder, name)) = inside.split_once('/').filter(|(_, name)| !name.is_empty()) else {
        return refuse("has no name after the folder");
    };
    if !folders.contains(&folder) {
        return refuse("is not in a folder for this kind of file");
    }
    if !name
        .chars()
        .all(|letter| letter == '/' || is_file_name_character(letter))
    {
        return refuse("has a character other than a-z, 0-9, '_', '-' and '/'");
    }
    if name.ends_with('/') {
        return refuse("ends with '/'");
    }
    if name.split('/').any(str::is_empty) {
        return refuse("has an empty folder name");
    }
    Ok(())
}

fn last_name(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

/// The asset that a file imported to `target` becomes.
pub fn imported_asset_key(source: &Path, target: &str) -> String {
    let extension = lower_extension(source);
    // The files that these name go beside them, in a folder of their own.
    if [".gltf", ".fbx"].contains(&extension.as_str()) {
        return format!("{target}/{}{extension}", last_name(target));
    }
    format!("{target}{extension}")
}

/// The prefab of a model has the same folders and name below prefabs/.
fn prefab_path_of(model: &str) -> String {
    let below = model.strip_prefix(GAME).unwrap_or(model);
    let below = below.strip_prefix("models/").unwrap_or(below);
    // A model with files of its own is in a folder of its name.
    let below = match below.rsplit_once('/') {
        Some((folder, name)) if last_name(folder) == name => folder,
        _ => below,
    };
    format!("{GAME}prefabs/{below}{PREFAB_SUFFIX}")
}

fn quoted(names: impl IntoIterator<Item = String>) -> String {
    let quoted = names.into_iter().map(|name| format!("'{name}'"));
    quoted.collect::<Vec<_>>().join(", ")
}

/// The files below the folder of a .gltf that it names, which come with it.
pub fn list_gltf_companions(source: &Path) -> Result<Vec<PathBuf>> {
    let files = list_gltf_files(&read_file(source)?)?;
    let is_outside = |file: &&PathBuf| {
        let mut parts = file.components();
        parts.any(|part| !matches!(part, Component::Normal(_) | Component::CurDir))
            || file.to_string_lossy().contains("://")
    };
    let outside: Vec<_> = files.iter().filter(is_outside).collect();
    if !outside.is_empty() {
        let message = format!(
            "the .gltf names {} outside its own folder; export it as .glb (one file) or keep its files beside or \
             below it",
            quoted(outside.into_iter().map(|file| path_text(file)))
        );
        return Err(Error::new(ErrorCode::Unsupported, message));
    }
    Ok(files)
}

pub(crate) fn wait_for<T>(mut look: impl FnMut() -> Option<T>) -> T {
    loop {
        if let Some(found) = look() {
            return found;
        }
        std::thread::sleep(Duration::from_millis(20));
    }
}

/// The image files an .fbx needs. Their paths are those of the computer that saved it, so all go into one folder.
fn list_fbx_textures(cooker: &Path, fbx: &Path) -> Result<Vec<PathBuf>> {
    let mut cook = CookProcess::list_fbx_textures(cooker, fbx)?;
    let report = wait_for(|| cook.take_report())?;
    for name in report["missing"].elements() {
        warn!(
            "'{}' names the image '{}', which is neither beside it nor in it: put the image beside the .fbx and \
             import again, or export the .fbx with its textures embedded",
            path_text(fbx),
            name.as_str().unwrap_or_default()
        );
    }
    let found = report["found"].elements().iter();
    Ok(found.filter_map(Json::as_str).map(PathBuf::from).collect())
}

/// The components that show a cooked model: a skinned one plays its first clip, any other one can be stood on.
pub fn model_components(key: &str, model: &CookedModel) -> Json {
    let mut components = json_object! {
        "Transform": Json::object(),
        "Mesh": json_object! { "mesh_asset_path": key },
    };
    let Some(skeleton) = &model.skeleton_path else {
        components.set(
            "Collider",
            json_object! { "shape": "StaticTriangleMesh", "mesh_asset_path": key },
        );
        return components;
    };
    // The skeleton leads to the humanoid avatar cooked with it.
    components.set(
        "SkinnedMesh",
        json_object! { "skeleton_asset_path": skeleton.as_str() },
    );
    components.set("Animator", Json::object());
    if let Some(clip) = model.animation_paths.first() {
        components.set(
            "AnimationClipPlayer",
            json_object! { "clip_asset_path": clip.as_str() },
        );
    }
    components
}

/// What the manifest says of the assets of one source. The engine may cook other sources meanwhile, whose assets stay.
struct ManifestEntries {
    manifest_file: PathBuf,
    source_key: String,
    /// `None` when there was no manifest.
    before: Option<Json>,
}

impl ManifestEntries {
    fn note(manifest_file: &Path, source_key: &str) -> Result<Self> {
        let has_manifest = manifest_file.is_file();
        let before = has_manifest.then(|| read_json_file(manifest_file));
        Ok(Self {
            manifest_file: manifest_file.to_owned(),
            source_key: source_key.to_owned(),
            before: before.transpose()?,
        })
    }

    fn put_back(&self) -> Result<()> {
        let cooked_folder = self.manifest_file.parent().unwrap_or(Path::new(""));
        let _lock = ExclusiveFileLock::acquire(&cooked_lock_file(cooked_folder))?;
        if !self.manifest_file.is_file() {
            return Ok(());
        }
        let mut manifest = read_json_file(&self.manifest_file)?;
        let is_of_source = |key: &str| is_asset_of_source(key, &self.source_key);
        for table in ["assets", "models"] {
            let entries = manifest[table].members_mut();
            entries.retain(|key, _| !is_of_source(key));
            let before = self.before.iter();
            let before = before.flat_map(|manifest| manifest[table].members());
            let before = before.filter(|(key, _)| is_of_source(key));
            entries.extend(before.map(|(key, entry)| (key.clone(), entry.clone())));
        }
        if self.before.is_none() && manifest["assets"].members().is_empty() {
            _ = std::fs::remove_file(&self.manifest_file);
            return Ok(());
        }
        write_file_atomic(&self.manifest_file, manifest.to_canonical_text().as_bytes())
    }
}

/// Puts the disk back as it was, unless the import went through.
struct Rollback {
    manifest: ManifestEntries,
    made: Vec<PathBuf>,
    overwritten: Vec<(PathBuf, Vec<u8>)>,
    is_done: bool,
}

impl Rollback {
    fn new(manifest: ManifestEntries) -> Self {
        Self {
            manifest,
            made: Vec::new(),
            overwritten: Vec::new(),
            is_done: false,
        }
    }

    /// Before the file is written.
    fn note(&mut self, file: &Path) -> Result<()> {
        if file.exists() {
            self.overwritten.push((file.to_owned(), read_file(file)?));
        } else {
            self.made.push(file.to_owned());
        }
        Ok(())
    }
}

impl Drop for Rollback {
    fn drop(&mut self) {
        if self.is_done {
            return;
        }
        for file in self.made.iter().rev() {
            // It may never have been written.
            _ = std::fs::remove_file(file);
        }
        for (file, before) in &self.overwritten {
            if let Err(problem) = write_file_atomic(file, before) {
                error!(
                    "A failed import left '{}' changed: {problem}",
                    path_text(file)
                );
            }
        }
        if let Err(problem) = self.manifest.put_back() {
            error!("A failed import left its assets in the manifest: {problem}");
        }
    }
}

struct Copy {
    from: PathBuf,
    to: PathBuf,
}

/// What an import will do, before it does anything.
struct Plan {
    kind: ImportKind,
    source: PathBuf,
    key: String,
    /// Where the asset lies in the game.
    asset_file: PathBuf,
    manifest_file: PathBuf,
    prefab_path: Option<String>,
    /// None for a file that is in the game's content already.
    copies: Vec<Copy>,
}

fn pick_cooker(runtime: &Runtime) -> Result<PathBuf> {
    let cooker = runtime.config().asset_cooker.clone().or_else(find_cooker);
    cooker.ok_or_else(|| {
        Error::new(
            ErrorCode::NotFound,
            "plana_cooker is not beside this program; build it (cargo build -p plana_cooker) to cook assets",
        )
    })
}

fn list_copies(runtime: &Runtime, source: &Path, asset_file: &Path) -> Result<Vec<Copy>> {
    let mut copies = vec![Copy {
        from: source.to_owned(),
        to: asset_file.to_owned(),
    }];
    let from_folder = source.parent().unwrap_or(Path::new(""));
    let to_folder = asset_file.parent().unwrap_or(Path::new(""));
    match lower_extension(source).as_str() {
        ".fbx" => {
            let textures = to_folder.join("textures");
            for from in list_fbx_textures(&pick_cooker(runtime)?, source)? {
                let to = textures.join(from.file_name().unwrap_or_default());
                copies.push(Copy { from, to });
            }
        }
        ".gltf" => {
            let companions = list_gltf_companions(source)?.into_iter();
            copies.extend(companions.map(|file| Copy {
                from: from_folder.join(&file),
                to: to_folder.join(&file),
            }));
        }
        _ => {}
    }
    Ok(copies)
}

impl Plan {
    fn make(runtime: &Runtime, source: &Path, target: Option<&str>) -> Result<Self> {
        let shown = path_text(source);
        if !source.is_absolute() || !source.is_file() {
            let message = format!("'{shown}' is not a file (source_path must be an absolute path)");
            return Err(Error::new(ErrorCode::NotFound, message));
        }
        let extension = lower_extension(source);
        let kind = ImportKind::of_extension(&extension)
            .ok_or_else(|| Error::new(ErrorCode::Unsupported, explain_refused(&extension)))?;
        let files = runtime.files();
        let Some(manifest_file) = files.resolve_mounted_write_path(GAME_MANIFEST) else {
            return Err(Error::new(
                ErrorCode::Refused,
                "no game content is open: asset_import writes into a game's content (game://), so open the Editor \
                 from a game project",
            ));
        };
        let in_game = files
            .find_content_path(source)
            .filter(|path| path.starts_with(GAME));
        if let Some(key) = in_game {
            return Self::for_file_in_game(kind, source, key, manifest_file);
        }

        let target = target.map_or_else(|| default_target(source, kind), str::to_owned);
        check_target(&target, kind)?;
        let key = imported_asset_key(source, &target);
        let asset_file = files
            .resolve_mounted_write_path(&key)
            .ok_or_else(|| Error::new(ErrorCode::Refused, format!("'{key}' cannot be written")))?;
        let copies = list_copies(runtime, source, &asset_file)?;
        Ok(Self {
            kind,
            source: source.to_owned(),
            key,
            asset_file,
            manifest_file,
            prefab_path: (kind == ImportKind::Model).then(|| prefab_path_of(&target)),
            copies,
        })
    }

    /// The file is the game's already: only its cook and its prefab are missing.
    fn for_file_in_game(
        kind: ImportKind,
        source: &Path,
        key: String,
        manifest_file: PathBuf,
    ) -> Result<Self> {
        if !is_cooked_game_file(&key[GAME.len()..]) {
            let message = format!(
                "'{}' is in a folder whose files are not cooked",
                path_text(source)
            );
            return Err(Error::new(ErrorCode::Refused, message));
        }
        let without_extension = key.rsplit_once('.').map_or(key.as_str(), |(path, _)| path);
        Ok(Self {
            kind,
            source: source.to_owned(),
            asset_file: source.to_owned(),
            manifest_file,
            prefab_path: (kind == ImportKind::Model).then(|| prefab_path_of(without_extension)),
            copies: Vec::new(),
            key,
        })
    }

    /// Every missing and every taken file at once, so a person need not try again for each.
    fn check_files(&self, replaces: bool) -> Result<()> {
        let missing = self.copies.iter().filter(|copy| !copy.from.is_file());
        let missing: Vec<_> = missing.map(|copy| path_text(&copy.from)).collect();
        if !missing.is_empty() {
            let message = format!(
                "'{}' names files that are not there: {}",
                path_text(&self.source),
                quoted(missing)
            );
            return Err(Error::new(ErrorCode::NotFound, message));
        }
        let taken = self.copies.iter().filter(|copy| copy.to.exists());
        let taken: Vec<_> = taken.map(|copy| path_text(&copy.to)).collect();
        if !taken.is_empty() && !replaces {
            let message = format!(
                "{} already exists; pick another target name, or replace it",
                quoted(taken)
            );
            return Err(Error::new(ErrorCode::Refused, message));
        }
        Ok(())
    }
}

fn copy_file(copy: &Copy) -> Result<()> {
    let folder = copy.to.parent().unwrap_or(Path::new(""));
    let copied = std::fs::create_dir_all(folder).and_then(|()| std::fs::copy(&copy.from, &copy.to));
    copied.map(|_| ()).map_err(|problem| {
        let message = format!(
            "could not copy '{}' to '{}': {problem}",
            path_text(&copy.from),
            path_text(&copy.to)
        );
        Error::new(ErrorCode::IoFailed, message)
    })
}

fn warn_of_missing_bones(key: &str, report: &Json) {
    for humanoid in report["humanoids"].elements() {
        let missing = humanoid["missing_required_bones"].elements().iter();
        let missing: Vec<_> = missing.filter_map(Json::as_str).collect();
        if !missing.is_empty() {
            warn!(
                "'{key}' has no bone found for {}, so humanoid clips do not play right on it. If it is a person, name \
                 its bones with humanoid_set_bones, or in {key}{SIDECAR_SUFFIX}: {{\"humanoid_bones\": {{\"leftHand\": \
                 \"<joint>\"}}}}",
                missing.join(", ")
            );
        }
    }
}

/// One file on its way into the open game's content. Dropping it before it ended stops the cook and takes the copies
/// back.
pub struct AssetImport {
    // Dropped first, so that the cooker writes nothing after the files are taken back.
    cook: CookProcess,
    rollback: Rollback,
    plan: Plan,
}

impl AssetImport {
    /// Without a target, `default_target` picks one. `replaces` takes the files of an earlier import.
    pub fn start(
        runtime: &Runtime,
        source: &Path,
        target: Option<&str>,
        replaces: bool,
    ) -> Result<Self> {
        let plan = Plan::make(runtime, source, target)?;
        plan.check_files(replaces)?;
        let cooker = pick_cooker(runtime)?;
        let mut rollback = Rollback::new(ManifestEntries::note(&plan.manifest_file, &plan.key)?);
        for copy in &plan.copies {
            rollback.note(&copy.to)?;
            copy_file(copy)?;
        }
        let cooked_folder = plan.manifest_file.parent().unwrap_or(Path::new(""));
        let cook = CookProcess::start(&cooker, &plan.asset_file, cooked_folder, &plan.key)?;
        Ok(Self {
            cook,
            rollback,
            plan,
        })
    }

    /// What was made, once the cook ended.
    pub fn try_finish(&mut self, runtime: &mut Runtime) -> Option<Result<Json>> {
        let report = self.cook.take_report()?;
        Some(report.and_then(|report| self.finish(runtime, report)))
    }

    /// Loads what the cooker made and writes the prefab.
    fn finish(&mut self, runtime: &mut Runtime, report: Json) -> Result<Json> {
        let loaded = runtime.load_asset_manifest(GAME_MANIFEST);
        loaded.context("the cooked asset does not load")?;
        let plan = &self.plan;
        let copied = plan.copies.iter().map(|copy| path_text(&copy.to));
        let mut answer = json_object! {
            "kind": plan.kind.name(),
            "asset": plan.key.as_str(),
            "files": copied.collect::<Vec<_>>(),
        };
        // A file of motion alone has nothing to place in a scene.
        let has_mesh = report["meshes_cooked"].as_u64().unwrap_or_default() > 0;
        if let Some(prefab) = plan.prefab_path.as_deref().filter(|_| has_mesh) {
            let prefab = write_model_prefab(runtime, prefab, &plan.key, &mut self.rollback)?;
            answer.set("prefab", prefab);
        }
        warn_of_missing_bones(&plan.key, &report);
        answer.set("cooked", report);
        self.rollback.is_done = true;
        info!("Imported '{}' as {}", path_text(&plan.source), plan.key);
        Ok(answer)
    }
}

/// Leaves a prefab of this model that is there already, which a person may have changed. One of another model keeps its
/// name, and the new one gets a number.
fn write_model_prefab(
    runtime: &mut Runtime,
    wanted: &str,
    key: &str,
    rollback: &mut Rollback,
) -> Result<String> {
    let files: &FileSystem = runtime.files();
    let quoted_key = format!("\"{key}\"");
    let without_suffix = wanted.trim_end_matches(PREFAB_SUFFIX);
    let mut number = 1;
    let mut path = wanted.to_owned();
    while files.exists(&path) {
        if String::from_utf8_lossy(&files.read(&path)?).contains(&quoted_key) {
            return Ok(path);
        }
        number += 1;
        path = format!("{without_suffix}_{number}{PREFAB_SUFFIX}");
    }
    let path = path.as_str();
    let model = runtime.assets().cooked_model(key).unwrap_or_default();
    let name = last_name(path).trim_end_matches(PREFAB_SUFFIX);
    let root = json_object! { "name": name, "components": model_components(key, &model) };
    let prefab = json_object! {
        "schema_version": SCHEMA_VERSION, "scene_name": name, "entities": vec![root],
    };
    if let Some(file) = files.resolve_mounted_write_path(path) {
        rollback.note(&file)?;
    }
    let written = files.write(path, &prefab.to_canonical_text());
    written.context("prefab")?;
    let read_back = runtime.world.load_prefab(&PrefabPath::from_text(path));
    read_back.context("the new prefab does not read back, so nothing was imported")?;
    Ok(path.to_owned())
}
