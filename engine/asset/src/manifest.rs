//! What a folder of cooked assets holds: which file each asset key stands for, and the parts of each model.

use std::collections::HashMap;

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::Mat4;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::NamedEnum;
use plana_platform::files::Files;

use crate::format::{AssetKind, MANIFEST_SCHEMA_VERSION};

#[derive(Clone, Debug, PartialEq)]
pub struct CookedModelNode {
    pub name: String,
    pub local_to_model: Mat4,
    /// Empty when the node draws nothing.
    pub mesh_path: String,
    pub skeleton_path: String,
    pub material_paths: Vec<String>,
}

impl Default for CookedModelNode {
    fn default() -> Self {
        Self {
            name: String::new(),
            local_to_model: Mat4::IDENTITY,
            mesh_path: String::new(),
            skeleton_path: String::new(),
            material_paths: Vec::new(),
        }
    }
}

/// The parts of a cooked model. A path of a part that it does not have is empty.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct CookedModel {
    pub logical_path: String,
    pub skeleton_path: String,
    pub avatar_path: String,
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

/// "game://" for "game://cooked/asset_manifest.json"; empty when the folder of the manifest is not in another.
fn root_of(manifest_path: &str) -> &str {
    let folder = manifest_path
        .rsplit_once('/')
        .map_or("", |(folder, _)| folder);
    folder.rfind('/').map_or("", |slash| &folder[..=slash])
}

fn read_assets(
    reader: &mut JsonObjectReader,
    root: &str,
    assets: &mut HashMap<String, CookedAsset>,
) {
    for key in reader.keys() {
        let mut path = String::new();
        let mut kind = String::new();
        if reader.find(key).is_some_and(Json::is_object) {
            reader.read_object(key, |asset| {
                asset.read_required("CookedPath", &mut path);
                asset.skip("ContentHash");
                asset.read("Kind", &mut kind);
            });
        } else {
            reader.read(key, &mut path);
        }
        if let Err(error) = check_asset_key(key) {
            reader.fail(key, error);
        } else if !path.is_empty() {
            let asset = CookedAsset {
                path: format!("{root}{path}"),
                kind: AssetKind::from_name(&kind),
            };
            assets.insert(key.clone(), asset);
        }
    }
}

fn read_path(reader: &mut JsonObjectReader, key: &str, path: &mut String) {
    reader.read(key, path);
    if !path.is_empty()
        && let Err(error) = check_asset_key(path)
    {
        reader.fail(key, error);
    }
}

fn read_paths(reader: &mut JsonObjectReader, key: &str, paths: &mut Vec<String>) {
    reader.read(key, paths);
    let filled = paths.iter().filter(|path| !path.is_empty());
    if let Some(error) = filled
        .map(|path| check_asset_key(path))
        .find_map(Result::err)
    {
        reader.fail(key, error);
    }
}

fn read_node(reader: &mut JsonObjectReader) -> CookedModelNode {
    let mut node = CookedModelNode::default();
    reader.read("Name", &mut node.name);
    read_path(reader, "Mesh", &mut node.mesh_path);
    read_path(reader, "Skeleton", &mut node.skeleton_path);
    read_paths(reader, "Materials", &mut node.material_paths);
    let matrix: Option<Vec<f32>> = reader.read_optional("Matrix");
    match matrix.as_deref().map(<&[f32; 16]>::try_from) {
        Some(Ok(columns)) => node.local_to_model = Mat4::from_cols_array(columns),
        Some(Err(_)) => reader.fail("Matrix", "must hold 16 numbers (column-major 4x4)"),
        None => {}
    }
    node
}

fn read_model(reader: &mut JsonObjectReader, logical_path: &str) -> CookedModel {
    let mut model = CookedModel {
        logical_path: logical_path.to_owned(),
        ..CookedModel::default()
    };
    read_path(reader, "Skeleton", &mut model.skeleton_path);
    read_path(reader, "Avatar", &mut model.avatar_path);
    read_paths(reader, "Animations", &mut model.animation_paths);
    if !reader.has("Nodes") {
        reader.fail("Nodes", "is required");
    }
    reader.read_array("Nodes", |node| model.nodes.push(read_node(node)));
    for node in &mut model.nodes {
        if node.skeleton_path.is_empty() {
            node.skeleton_path.clone_from(&model.skeleton_path);
        }
    }
    model
}

impl Manifest {
    pub fn read(files: &dyn Files, path: &str) -> Result<Self> {
        let root = files.read_json(path).context("asset manifest")?;
        let mut reader = JsonObjectReader::new(&root, "asset manifest");
        let mut schema_version = 0_u32;
        reader.read("SchemaVersion", &mut schema_version);
        if !reader.has_error() && schema_version != MANIFEST_SCHEMA_VERSION {
            return Err(Error::new(
                ErrorCode::Unsupported,
                format!(
                    "asset manifest '{path}' is SchemaVersion {schema_version} (expected {MANIFEST_SCHEMA_VERSION}); \
                     build again to recook the assets"
                ),
            ));
        }
        let mut manifest = Self::default();
        reader.read_object("Assets", |assets| {
            read_assets(assets, root_of(path), &mut manifest.assets);
        });
        reader.read_object("Models", |models| {
            for key in models.keys() {
                models.read_object(key, |model| {
                    manifest.models.insert(key.clone(), read_model(model, key));
                });
            }
        });
        reader
            .finish()
            .context(format_args!("malformed asset manifest '{path}'"))?;
        Ok(manifest)
    }
}
