//! The C++ tests of `tests/cooker`, in Rust.

mod body_shapes;
mod conventions;
mod cooked_files;
mod gltf;
mod ies;
mod material_files;
mod mesh_lods;
mod mesh_tangents;
mod sidecar;
mod textures;

use std::path::{Path, PathBuf};
use std::sync::Arc;

use bytemuck::CheckedBitPattern;
use plana_asset::asset_manager::{AssetManager, LoadedAsset};
use plana_asset::format::{Container, SubmeshRecord, chunk};
use plana_cooker::gltf_cook::{GltfCookOptions, GltfCookSummary, cook_gltf_file};
use plana_cooker::mesh::{RawMesh, cook_mesh_data};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::uuid::Uuid;
use plana_platform::files::Files;
use tempfile::TempDir;

/// The engine's `content` folder.
fn content() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content")
}

/// A folder that is both the engine's and the game's content.
struct ContentFolder(TempDir);

impl ContentFolder {
    fn new() -> Self {
        Self(tempfile::tempdir().unwrap())
    }

    fn path(&self, name: &str) -> PathBuf {
        self.0.path().join(name)
    }

    fn cooked(&self) -> PathBuf {
        self.path("cooked")
    }

    /// Writes a file and returns its path.
    fn write(&self, name: &str, bytes: impl AsRef<[u8]>) -> PathBuf {
        let path = self.path(name);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(&path, bytes).unwrap();
        path
    }

    /// Copies a file of the engine's content and returns its path.
    fn copy(&self, from: &str, name: &str) -> PathBuf {
        self.write(name, std::fs::read(content().join(from)).unwrap())
    }

    fn try_cook_model(&self, input: &Path, key: &str) -> Result<GltfCookSummary> {
        let options = GltfCookOptions {
            key: key.to_owned(),
            ..GltfCookOptions::default()
        };
        cook_gltf_file(input, &self.cooked(), &options)
    }

    fn cook_model(&self, input: &Path, key: &str) -> GltfCookSummary {
        self.try_cook_model(input, key).unwrap()
    }

    fn assets(&self) -> AssetManager {
        let assets = AssetManager::new(Arc::new(FolderFiles(self.0.path().to_owned())));
        assets.load_manifest("cooked/asset_manifest.json").unwrap();
        assets
    }

    fn load<T: LoadedAsset>(&self, key: &str) -> Arc<T> {
        let lease = self.assets().load_now::<T>(key);
        if let Some(error) = lease.error() {
            panic!("{key}: {error}");
        }
        lease.get().unwrap().clone()
    }

    fn manifest(&self) -> Json {
        read_json(&self.path("cooked/asset_manifest.json"))
    }
}

fn read_json(file: &Path) -> Json {
    Json::parse(&std::fs::read(file).unwrap()).unwrap()
}

struct FolderFiles(PathBuf);

impl Files for FolderFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let inside = path.split_once("://").map_or(path, |(_, inside)| inside);
        std::fs::read(self.0.join(inside))
            .map_err(|error| Error::new(ErrorCode::NotFound, error.to_string()))
            .context(path)
    }
    fn write(&self, _: &str, _: &str) -> Result<()> {
        unreachable!("no asset is written")
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

fn read_chunk<T: CheckedBitPattern>(container: &[u8], id: u32) -> Vec<T> {
    let container = Container::parse(container).unwrap();
    container.optional_array(id).unwrap()
}

/// The bytes of the cooked mesh and its first submesh.
fn cook_mesh(mesh: &RawMesh) -> (Vec<u8>, SubmeshRecord) {
    let bytes = cook_mesh_data(mesh, Uuid::default()).unwrap().bytes;
    let submeshes = read_chunk(&bytes, chunk::SUBMESH_TABLE);
    (bytes, submeshes[0])
}

/// Fails unless the result is an error that says `expected`.
#[track_caller]
fn assert_fails<T>(result: Result<T>, expected: &str) -> Error {
    let Err(error) = result else {
        panic!("expected an error with '{expected}'");
    };
    let text = error.to_string();
    assert!(text.contains(expected), "'{text}' lacks '{expected}'");
    error
}

#[track_caller]
fn assert_near(value: f32, expected: f32, margin: f32) {
    assert!(
        (value - expected).abs() <= margin,
        "{value} is not {expected}"
    );
}
