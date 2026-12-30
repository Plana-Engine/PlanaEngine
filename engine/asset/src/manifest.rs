//! What a folder of cooked assets holds: which file each asset key stands for, and the parts of each model.

use std::collections::HashMap;

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::math::Mat4;
use plana_core::reader::{JsonObjectReader, read_object, read_object_allowing_unknown};
use plana_core::reflect::NamedEnum;

use crate::format::{AssetKind, MANIFEST_SCHEMA_VERSION};

#[derive(Clone, Debug, PartialEq)]
pub struct CookedModelNode {
    pub name: String,
    pub local_to_model: Mat4,
    /// `None` when the node draws nothing.
    pub mesh_path: Option<String>,
    pub skeleton_path: Option<String>,
    pub material_paths: Vec<String>,
    /// What this part of a terrain is made of, the name of a `SurfaceType`; `None` when that is not its own.
    pub surface: Option<String>,
}

/// The parts of a cooked model.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct CookedModel {
    pub logical_path: String,
    pub skeleton_path: Option<String>,
    pub avatar_path: Option<String>,
    pub animation_paths: Vec<String>,
    pub nodes: Vec<CookedModelNode>,
}

pub(crate) struct CookedAsset {
    pub path: String,
    pub kind: Option<AssetKind>,
}

#[derive(Default)]
pub(crate) struct Manifest {
    pub assets: HashMap<String, CookedAsset>,
    pub models: HashMap<String, CookedModel>,
}

/// Fails unless the key names its content root.
pub fn check_asset_key(key: &str) -> Result<()> {
    let inside = ["engine://", "game://"]
        .iter()
        .find_map(|root| key.strip_prefix(root));
    if inside.is_some_and(|inside| !inside.is_empty()) && !key.contains('\\') {
        return Ok(());
    }
    bail!(
        "asset key '{key}' does not name its content root; write it as 'engine://models/<model file>/...' or \
         'game://...'"
    )
}

/// Every asset has the key of its source, or one below it: a model's meshes, materials and clips.
pub fn is_asset_of_source(key: &str, source_key: &str) -> bool {
    let rest = key.strip_prefix(source_key);
    rest.is_some_and(|rest| rest.is_empty() || rest.starts_with('/'))
}

/// "game://" for "game://cooked/asset_manifest.json"; empty when the folder of the manifest is not in another.
fn root_of(manifest_path: &str) -> &str {
    let folder = manifest_path
        .rsplit_once('/')
        .map_or("", |(folder, _)| folder);
    folder.rfind('/').map_or("", |slash| &folder[..=slash])
}

fn read_asset(assets: &JsonObjectReader, key: &str, root: &str) -> Result<Option<CookedAsset>> {
    let (path, kind): (String, String) = if assets.find(key).is_some_and(Json::is_object) {
        let entry = assets.object(key, |asset| {
            let path = asset.required("cooked_path")?;
            asset.skip("content_hash");
            Ok((path, asset.get_or_default("kind")?))
        })?;
        entry.unwrap_or_default()
    } else {
        (assets.required(key)?, String::new())
    };
    check_asset_key(key).map_err(|error| assets.error(key, error))?;
    Ok((!path.is_empty()).then(|| CookedAsset {
        path: format!("{root}{path}"),
        kind: AssetKind::from_name(&kind),
    }))
}

fn read_assets(assets: &JsonObjectReader, root: &str) -> Result<HashMap<String, CookedAsset>> {
    let mut found = HashMap::new();
    for key in assets.keys() {
        if let Some(asset) = read_asset(assets, key, root)? {
            found.insert(key.clone(), asset);
        }
    }
    Ok(found)
}

/// `None` for a path that is missing or empty.
fn read_path(reader: &JsonObjectReader, key: &str) -> Result<Option<String>> {
    let path = reader.get::<String>(key)?.filter(|path| !path.is_empty());
    if let Some(path) = &path {
        check_asset_key(path).map_err(|error| reader.error(key, error))?;
    }
    Ok(path)
}

fn read_paths(reader: &JsonObjectReader, key: &str) -> Result<Vec<String>> {
    let paths: Vec<String> = reader.get_or_default(key)?;
    for path in paths.iter().filter(|path| !path.is_empty()) {
        check_asset_key(path).map_err(|error| reader.error(key, error))?;
    }
    Ok(paths)
}

fn read_matrix(reader: &JsonObjectReader, key: &str) -> Result<Mat4> {
    let numbers: Option<Vec<f32>> = reader.get_nullable(key)?;
    match numbers.as_deref().map(<&[f32; 16]>::try_from) {
        Some(Ok(columns)) => Ok(Mat4::from_cols_array(columns)),
        Some(Err(_)) => Err(reader.error(key, "must hold 16 numbers (column-major 4x4)")),
        None => Ok(Mat4::IDENTITY),
    }
}

fn read_model(model: &JsonObjectReader, logical_path: &str) -> Result<CookedModel> {
    let skeleton_path = read_path(model, "skeleton")?;
    let avatar_path = read_path(model, "avatar")?;
    let animation_paths = read_paths(model, "animations")?;
    if !model.has("nodes") {
        return Err(model.error("nodes", "is required"));
    }
    let nodes = model.array("nodes", |node| {
        Ok(CookedModelNode {
            name: node.get_or_default("name")?,
            mesh_path: read_path(node, "mesh")?,
            skeleton_path: read_path(node, "skeleton")?.or_else(|| skeleton_path.clone()),
            material_paths: read_paths(node, "materials")?,
            local_to_model: read_matrix(node, "matrix")?,
            surface: node.get("surface")?,
        })
    })?;
    Ok(CookedModel {
        logical_path: logical_path.to_owned(),
        skeleton_path,
        avatar_path,
        animation_paths,
        nodes,
    })
}

fn read_models(models: &JsonObjectReader) -> Result<HashMap<String, CookedModel>> {
    let mut found = HashMap::new();
    for key in models.keys() {
        if let Some(model) = models.object(key, |model| read_model(model, key))? {
            found.insert(key.clone(), model);
        }
    }
    Ok(found)
}

impl Manifest {
    pub fn read(files: &dyn Files, path: &str) -> Result<Self> {
        const NAME: &str = "asset manifest";
        let malformed = format_args!("malformed asset manifest '{path}'");
        let root = files.read_json(path).context(NAME)?;
        // Another version may hold other keys, so it is read before the rest.
        let version =
            read_object_allowing_unknown(&root, NAME, |root| root.get_or("schema_version", 0_u32))
                .context(malformed)?;
        if version != MANIFEST_SCHEMA_VERSION {
            return Err(Error::new(
                ErrorCode::Unsupported,
                format!(
                    "asset manifest '{path}' is schema_version {version} (expected {MANIFEST_SCHEMA_VERSION}); \
                     build again to recook the assets"
                ),
            ));
        }
        read_object(&root, NAME, |root| {
            root.skip("schema_version");
            let assets = root.object("assets", |assets| read_assets(assets, root_of(path)))?;
            let models = root.object("models", read_models)?;
            Ok(Self {
                assets: assets.unwrap_or_default(),
                models: models.unwrap_or_default(),
            })
        })
        .context(malformed)
    }
}
