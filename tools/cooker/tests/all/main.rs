//! The tests of `plana_cooker` as one program, which links faster than one for each file.

mod body_shapes;
mod cloth_folds;
mod collision;
mod command_line;
mod content;
mod conventions;
mod cook_record;
mod cooked_files;
mod cooking_cache;
mod drawn_maps;
mod engine_code_assets;
mod errors;
mod far_mesh;
mod far_view;
mod fbx;
mod fracture;
mod game_packages;
mod gltf;
mod humanoid;
mod ies;
mod imported_models;
mod imports;
mod material_files;
mod mesh_emission;
mod mesh_lods;
mod mesh_tangents;
mod mmd_rig;
mod recook;
mod sea_shore;
mod sidecar;
mod skinned_mesh_space;
mod sounds;
mod terrain;
mod textures;
mod toon_materials;
mod video_stills;
mod vmd;
mod vrm_metadata;
mod water_flow;
mod water_simulation;

use std::path::{Path, PathBuf};
use std::sync::Arc;

use bytemuck::CheckedBitPattern;
use plana_asset::asset_manager::{AssetManager, LoadedAsset};
use plana_asset::format::{Container, SubmeshRecord, chunk};
use plana_cooker::app;
use plana_cooker::glb_writer::GlbWriter;
use plana_cooker::gltf_cook::{GltfCookOptions, GltfCookSummary, cook_gltf_file};
use plana_cooker::mesh::{RawMesh, cook_mesh_data};
use plana_core::error::{Error, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::uuid::Uuid;
use tempfile::TempDir;

/// The engine's `content` folder.
fn content() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../engine/content")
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
            key: Some(key.to_owned()),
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
            .map_err(|error| Error::not_found(error.to_string()))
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
    let bytes = cook_mesh_data(mesh, Uuid::NIL).unwrap().bytes;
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

/// Runs the cooker's command line and returns its exit code.
fn run_cooker(args: &[&str]) -> u8 {
    app::run(&args.iter().map(|&arg| arg.to_owned()).collect::<Vec<_>>())
}

/// The corners of the two triangles of a quad.
fn quad([a, b, c, d]: [Vec3; 4]) -> [Vec3; 6] {
    [a, b, c, a, c, d]
}

/// A model of loose triangles. The cooked one faces the other way.
fn triangles_model(corners: &[Vec3]) -> Vec<u8> {
    let mut glb = GlbWriter::default();
    let values: Vec<f32> = corners.iter().flat_map(Vec3::to_array).collect();
    let positions = glb.add_floats("VEC3", corners.len(), &values);
    let primitive = json_object! {"attributes": json_object! {"POSITION": positions}};
    glb.append("meshes", json_object! {"primitives": vec![primitive]});
    glb.append("nodes", json_object! {"mesh": 0});
    glb.append("scenes", json_object! {"nodes": vec![0]});
    glb.root.set("scene", 0);
    glb.finish()
}
