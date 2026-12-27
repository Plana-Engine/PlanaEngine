//! Cooks `.material.json` files, which can take their look from a parent, and the materials of models.

use std::collections::BTreeMap;
use std::path::{Component, Path, PathBuf};

use crate::files::{self, CookedFile, path_text};
use crate::format::{self, AssetKind, Chunk, Cooked, MaterialRecord, TextureSlot, chunk};
use crate::material_rule::{apply_material_rule, is_material_rule_field};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::JsonObjectReader;
use plana_core::uuid::Uuid;

const FILE_SUFFIX: &str = ".material.json";
const INSTANCE_SCHEMA_VERSION: u32 = 1;
const MAX_PARENT_DEPTH: usize = 16;
const OWN_KEYS: [&str; 4] = ["schema_version", "parent", "custom_shader", "source_name"];

#[derive(Clone, Default)]
pub struct Material {
    pub key: String,
    pub source_name: String,
    pub record: MaterialRecord,
    pub textures: BTreeMap<TextureSlot, String>,
    pub custom_shader: String,
}

pub fn cook_material_data(material: &Material, source_hash: Uuid) -> Result<Cooked> {
    let mut textures = Json::object();
    for (slot, path) in &material.textures {
        textures.set(slot.key(), path.as_str());
    }
    let mut meta =
        json_object! { "source_name": material.source_name.as_str(), "textures": textures };
    if !material.custom_shader.is_empty() {
        meta.set("custom_shader_path", material.custom_shader.as_str());
    }
    let meta = meta.to_compact_text();
    let chunks = [
        Chunk::new(chunk::MATERIAL_HEADER, bytemuck::bytes_of(&material.record)),
        Chunk::new(chunk::JSON_METADATA, meta.as_bytes()),
    ];
    format::serialize_container(AssetKind::Material, source_hash, &chunks)
        .context("material container")
}

pub fn is_material_file_name(file_name: &str) -> bool {
    let lower = file_name.to_ascii_lowercase();
    lower.len() > FILE_SUFFIX.len() && lower.ends_with(FILE_SUFFIX)
}

fn texture_key_of(slot: TextureSlot) -> String {
    format!("{}_texture", slot.key())
}

fn is_known_key(key: &str) -> bool {
    is_material_rule_field(key)
        || OWN_KEYS.contains(&key)
        || TextureSlot::ALL
            .iter()
            .any(|&slot| texture_key_of(slot) == key)
}

fn parse_json_file(file: &Path) -> Result<Json> {
    let text = files::read_file(file).context("Cannot open material file")?;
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

/// Checks the form of a texture path as the engine's `CheckAssetPathForm` does.
fn check_texture_path(path: &str) -> std::result::Result<(), String> {
    if path.contains('\\') {
        return Err(format!(
            "'{path}' is not a texture path: use forward slashes"
        ));
    }
    if !files::has_content_root(path) {
        return Err(format!(
            "'{path}' is not a texture path: it does not name its content root; write it as 'engine://...' or \
             'game://...' (python scripts/content/migrate_scenes.py converts old scenes)"
        ));
    }
    Ok(())
}

fn check_custom_shader(path: &str) -> std::result::Result<(), String> {
    files::check_content_root(path).map_err(|error| error.message)?;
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

/// An empty path takes away the one that the parent gave.
fn read_path(
    reader: &mut JsonObjectReader,
    key: &str,
    check: fn(&str) -> std::result::Result<(), String>,
) -> Option<String> {
    let path = reader.read_optional::<String>(key)?;
    if !path.is_empty()
        && let Err(message) = check(&path)
    {
        reader.fail(key, message);
    }
    Some(path)
}

fn apply_material_json(document: &Json, error_path: &str, material: &mut Material) -> Result<()> {
    if let Some(unknown) = document.members().keys().find(|key| !is_known_key(key)) {
        bail!("{error_path}: unknown key '{unknown}'");
    }
    let mut reader = JsonObjectReader::allowing_unknown(document, error_path);
    if let Some(version) = reader.read_optional::<u32>("schema_version")
        && version != INSTANCE_SCHEMA_VERSION
    {
        reader.fail(
            "schema_version",
            format_args!(
                "unsupported schema_version {version} (expected {INSTANCE_SCHEMA_VERSION})"
            ),
        );
    }
    reader.read("source_name", &mut material.source_name);
    if let Some(shader) = read_path(&mut reader, "custom_shader", check_custom_shader) {
        material.custom_shader = shader;
    }
    for &slot in TextureSlot::ALL {
        match read_path(&mut reader, &texture_key_of(slot), check_texture_path) {
            None => {}
            Some(path) if path.is_empty() => drop(material.textures.remove(&slot)),
            Some(path) => drop(material.textures.insert(slot, path)),
        }
    }
    reader.finish()?;
    material.record = apply_material_rule(document, &material.record, error_path)?;
    Ok(())
}

fn engine_content_root_for(content_root: &Path) -> PathBuf {
    let games = content_root.parent().and_then(Path::parent);
    match games
        .filter(|games| games.file_name().is_some_and(|name| name == "games"))
        .and_then(Path::parent)
    {
        Some(engine) => engine.join("content"),
        None => content_root.to_owned(),
    }
}

fn resolve_parent_path(child: &Path, reference: &str) -> Result<PathBuf> {
    if reference.is_empty() {
        bail!("parent must not be empty");
    }
    if reference.contains('\\') {
        bail!("parent must use forward slashes");
    }
    let engine_path = reference.strip_prefix("engine://");
    if let Some(relative) = engine_path.or_else(|| reference.strip_prefix("game://")) {
        if relative.contains("..") {
            bail!("parent must not contain '..'");
        }
        let folders = child.ancestors().skip(1);
        let Some(content_root) = folders
            .into_iter()
            .find(|folder| folder.file_name().is_some_and(|n| n == "content"))
        else {
            return Err(Error::new(
                ErrorCode::NotFound,
                format!(
                    "Cannot resolve '{reference}' because '{}' is not inside a content/ directory",
                    path_text(child)
                ),
            ));
        };
        let root = if engine_path.is_some() {
            engine_content_root_for(content_root)
        } else {
            content_root.to_owned()
        };
        return Ok(root.join(relative));
    }
    if Path::new(reference)
        .components()
        .next()
        .is_some_and(|part| matches!(part, Component::RootDir))
    {
        bail!("parent must be a relative path or an engine:// or game:// path");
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
        match document.get("parent") {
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

pub struct MaterialCookSummary {
    pub key: String,
    pub custom_shader: String,
    pub parent_files: Vec<String>,
    pub file: CookedFile,
}

pub fn cook_material_file(
    input: &Path,
    output: &Path,
    key: &str,
    force: bool,
) -> Result<MaterialCookSummary> {
    if !input.is_file() {
        return Err(Error::new(
            ErrorCode::NotFound,
            format!("Material file not found: '{}'", path_text(input)),
        ));
    }
    let file_name = files::file_name_text(input);
    let key = if key.is_empty() {
        format!("engine://materials/{file_name}")
    } else {
        key.to_owned()
    };
    files::check_content_root(&key)?;
    let source_name = if is_material_file_name(&file_name) {
        file_name[..file_name.len() - FILE_SUFFIX.len()].to_owned()
    } else {
        input
            .file_stem()
            .unwrap_or_default()
            .to_string_lossy()
            .into_owned()
    };
    let mut material = Material {
        key,
        source_name,
        ..Material::default()
    };
    let parent_files = load_material_hierarchy(input, &mut material)?;
    let cooked = cook_material_data(&material, Uuid::from_name(&material.key))?;
    let file =
        files::write_cooked_asset(output, &material.key, AssetKind::Material, &cooked, force)?;
    Ok(MaterialCookSummary {
        key: material.key,
        custom_shader: material.custom_shader,
        parent_files,
        file,
    })
}
