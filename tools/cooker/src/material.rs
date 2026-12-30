//! Cooks `.material.json` files, which can take their look from a parent, and the materials of models.

use std::path::{Component, Path, PathBuf};

use crate::files::{self, CookedFile, sidecar_path_of};
use crate::format::{self, AssetKind, Chunk, Cooked, TextureSlot, chunk};
use crate::texture::{TextureSemantic, is_image_extension, read_image_semantic};
use plana_asset::manifest::check_asset_key;
use plana_asset::material::Material;
use plana_asset::material_rule::{apply_material_rule, is_material_rule_field};
use plana_asset::source_files::{MATERIAL_SUFFIX, has_suffix, lower_extension};
use plana_core::asset_path::check_form;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::{JsonObjectReader, read_object_allowing_unknown};
use plana_core::reflect::NamedEnum;
use plana_core::uuid::Uuid;
use plana_platform::disk::{path_text, read_file};
use plana_platform::file_system::{FileSystem, FileSystemConfig};
use plana_platform::known_games::is_game;

const INSTANCE_SCHEMA_VERSION: u32 = 1;
const MAX_PARENT_DEPTH: usize = 16;
const OWN_KEYS: [&str; 4] = ["schema_version", "parent", "custom_shader", "source_name"];

pub fn cook_material_data(material: &Material, source_hash: Uuid) -> Result<Cooked> {
    let mut textures = Json::object();
    for (slot, path) in material.textures.iter() {
        textures.set(slot.name(), path);
    }
    let mut meta =
        json_object! { "source_name": material.source_name.as_str(), "textures": textures };
    if let Some(shader) = &material.custom_shader {
        meta.set("custom_shader_path", shader);
    }
    if let Some(folds) = &material.cloth_folds {
        meta.set("cloth_folds_path", folds);
    }
    if material.layer_materials.iter().any(|path| !path.is_empty()) {
        meta.set("layer_material_paths", material.layer_materials.to_vec());
    }
    let meta = meta.to_compact_text();
    let chunks = [
        Chunk::new(chunk::MATERIAL_HEADER, bytemuck::bytes_of(&material.record)),
        Chunk::new(chunk::JSON_METADATA, meta.as_bytes()),
    ];
    format::serialize_container(AssetKind::Material, source_hash, &chunks)
        .context("material container")
}

fn texture_key_of(slot: TextureSlot) -> String {
    format!("{}_texture", slot.name())
}

fn is_known_key(key: &str) -> bool {
    is_material_rule_field(key)
        || OWN_KEYS.contains(&key)
        || TextureSlot::ALL
            .iter()
            .any(|&(_, slot)| texture_key_of(slot) == key)
}

fn parse_json_file(file: &Path) -> Result<Json> {
    let text = read_file(file).context("Cannot open material file")?;
    let parsed =
        Json::parse(&text).context(format_args!("Invalid JSON in '{}'", path_text(file)))?;
    if !parsed.is_object() {
        bail!(
            "Material file '{}' must contain a JSON object",
            path_text(file)
        );
    }
    Ok(parsed)
}

fn check_texture_path(path: &str) -> std::result::Result<(), String> {
    check_form::<plana_core::asset_path::Texture>(path).map_err(|error| error.message)
}

fn check_custom_shader(path: &str) -> std::result::Result<(), String> {
    check_asset_key(path).map_err(|error| error.message)?;
    if path.contains("..") {
        return Err("must use forward slashes without '..'".to_owned());
    }
    let is_slang = Path::new(path)
        .extension()
        .is_some_and(|extension| extension == "slang");
    if is_slang {
        Ok(())
    } else {
        Err("must name a .slang file".to_owned())
    }
}

/// Sets the path that the file names. An empty one takes away the one that the parent gave.
fn read_path(
    reader: &JsonObjectReader,
    key: &str,
    check: fn(&str) -> std::result::Result<(), String>,
    path: &mut Option<String>,
) -> Result<()> {
    let Some(named) = reader.get_nullable::<String>(key)? else {
        return Ok(());
    };
    if named.is_empty() {
        *path = None;
        return Ok(());
    }
    check(&named).map_err(|message| reader.error(key, message))?;
    *path = Some(named);
    Ok(())
}

fn apply_material_json(document: &Json, error_path: &str, material: &mut Material) -> Result<()> {
    if let Some(unknown) = document.members().keys().find(|key| !is_known_key(key)) {
        bail!("{error_path}: unknown key '{unknown}'");
    }
    read_object_allowing_unknown(document, error_path, |fields| {
        if let Some(version) = fields.get_nullable::<u32>("schema_version")?
            && version != INSTANCE_SCHEMA_VERSION
        {
            let message = format_args!(
                "unsupported schema_version {version} (expected {INSTANCE_SCHEMA_VERSION})"
            );
            return Err(fields.error("schema_version", message));
        }
        if let Some(name) = fields.get("source_name")? {
            material.source_name = name;
        }
        let shader = &mut material.custom_shader;
        read_path(fields, "custom_shader", check_custom_shader, shader)?;
        for &(_, slot) in TextureSlot::ALL {
            let path = &mut material.textures[slot];
            read_path(fields, &texture_key_of(slot), check_texture_path, path)?;
        }
        Ok(())
    })?;
    material.record = apply_material_rule(document, &material.record, error_path)?;
    Ok(())
}

/// `content_root` is the engine's own, or that of a game in the engine's `samples/` or outside the engine.
fn find_engine_file(content_root: &Path, relative: &str) -> PathBuf {
    let checkout = content_root.ancestors().nth(3);
    let of_checkout = checkout.map(|checkout| checkout.join("engine/content"));
    if let Some(engine) = of_checkout.filter(|engine| engine.is_dir()) {
        return engine.join(relative);
    }
    let is_of_game = content_root.parent().is_some_and(is_game);
    let of_this_engine = is_of_game.then(|| {
        let files = FileSystem::open(&FileSystemConfig::default());
        files.find_mounted_loose_file(&format!("engine://{relative}"))
    });
    of_this_engine
        .flatten()
        .unwrap_or_else(|| content_root.join(relative))
}

/// Where the file `reference` ("engine://" or "game://") lies for the material file `material`; `None` when that is not
/// in a content folder.
fn find_content_file(material: &Path, reference: &str) -> Option<PathBuf> {
    let mut folders = material.ancestors().skip(1);
    let content_root =
        folders.find(|folder| folder.file_name().is_some_and(|name| name == "content"))?;
    match reference.strip_prefix("engine://") {
        Some(relative) => Some(find_engine_file(content_root, relative)),
        None => Some(content_root.join(reference.strip_prefix("game://")?)),
    }
}

fn resolve_parent_path(child: &Path, reference: &str) -> Result<PathBuf> {
    if reference.is_empty() {
        bail!("Parent must not be empty");
    }
    if reference.contains('\\') {
        bail!("Parent must use forward slashes");
    }
    if reference.starts_with("engine://") || reference.starts_with("game://") {
        if reference.contains("..") {
            bail!("Parent must not contain '..'");
        }
        return find_content_file(child, reference).ok_or_else(|| {
            Error::not_found(format!(
                "Cannot resolve '{reference}' because '{}' is not inside a content/ directory",
                path_text(child)
            ))
        });
    }
    if Path::new(reference)
        .components()
        .next()
        .is_some_and(|part| matches!(part, Component::RootDir))
    {
        bail!("Parent must be a relative path or an engine:// or game:// path");
    }
    Ok(child.with_file_name("").join(reference))
}

/// Applies the parents of a material file, then the file itself. Returns the parent files.
fn load_material_hierarchy(file: &Path, material: &mut Material) -> Result<Vec<String>> {
    let mut documents: Vec<(PathBuf, Json)> = Vec::new();
    let mut seen = Vec::new();
    let mut next = Some(file.to_owned());
    while let Some(current) = next.take() {
        if documents.len() > MAX_PARENT_DEPTH {
            bail!("Material parent chain exceeds maximum depth of {MAX_PARENT_DEPTH}");
        }
        let canonical = current.canonicalize().unwrap_or_else(|_| current.clone());
        if seen.contains(&canonical) {
            bail!(
                "Circular material parent reference involving '{}'",
                path_text(&current)
            );
        }
        seen.push(canonical);
        let document = parse_json_file(&current)?;
        match &document["parent"] {
            Json::Null => {}
            Json::String(parent) => {
                next = Some(resolve_parent_path(&current, parent).context(path_text(&current))?);
            }
            _ => bail!("{}: 'parent' must be a string", path_text(&current)),
        }
        documents.push((current, document));
    }
    for (path, document) in documents.iter().rev() {
        apply_material_json(document, &path_text(path), material)?;
    }
    Ok(documents
        .iter()
        .skip(1)
        .map(|(path, _)| path_text(path))
        .collect())
}

/// Refuses an image of colors where the shader reads directions or amounts. Returns the files that say what the images
/// hold.
fn check_images_without_colors(input: &Path, material: &Material) -> Result<Vec<String>> {
    let mut read_files = Vec::new();
    for slot in [TextureSlot::Normal, TextureSlot::Detail, TextureSlot::Orm] {
        let Some(path) = &material.textures[slot] else {
            continue;
        };
        // The cook of a model knows what its textures are for.
        let is_image = is_image_extension(&lower_extension(Path::new(path)));
        let Some(image) = find_content_file(input, path).filter(|_| is_image) else {
            continue;
        };
        read_files.extend([path_text(&image), path_text(&sidecar_path_of(&image))]);
        if image.is_file() && read_image_semantic(&image)? == TextureSemantic::BaseColorSrgb {
            bail!(
                r#"{}: '{path}' is cooked as an image of colors, which bends its values: write {{"unrelated_channels": true}} into '{}'"#,
                texture_key_of(slot),
                path_text(&sidecar_path_of(&image))
            );
        }
    }
    Ok(read_files)
}

pub struct MaterialCookSummary {
    pub key: String,
    pub custom_shader: Option<String>,
    /// Its parents, and the images it checked.
    pub read_files: Vec<String>,
    pub file: CookedFile,
}

pub fn cook_material_file(
    input: &Path,
    output: &Path,
    key: Option<&str>,
    force: bool,
) -> Result<MaterialCookSummary> {
    if !input.is_file() {
        return Err(Error::not_found(format!(
            "Material file not found: '{}'",
            path_text(input)
        )));
    }
    let file_name = files::file_name_text(input);
    let key = files::choose_key(key, "materials", input)?;
    let source_name = if has_suffix(&file_name, MATERIAL_SUFFIX) {
        file_name[..file_name.len() - MATERIAL_SUFFIX.len()].to_owned()
    } else {
        input
            .file_stem()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned()
    };
    let mut material = Material {
        logical_path: key,
        source_name,
        ..Material::default()
    };
    let mut read_files = load_material_hierarchy(input, &mut material)?;
    read_files.extend(check_images_without_colors(input, &material)?);
    let cooked = cook_material_data(&material, Uuid::from_name(&material.logical_path))?;
    let file = files::write_cooked_asset(
        output,
        &material.logical_path,
        AssetKind::Material,
        &cooked,
        force,
    )?;
    Ok(MaterialCookSummary {
        key: material.logical_path,
        custom_shader: material.custom_shader,
        read_files,
        file,
    })
}
