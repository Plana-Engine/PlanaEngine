//! The tests of `plana_asset` as one program, which links faster than one for each file.

mod asset_manager;
mod broken_files;
mod builtin_primitives;
mod cloth_folds;
mod format;
mod humanoid;
mod manifest;
mod material_rule;
mod mesh_codec;
mod packed_vertex;
mod source_files;
mod swap;
mod terrain;
mod water_flow;

use std::collections::BTreeMap;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};

use bytemuck::bytes_of;
use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{
    AssetKind, Chunk, LodSlice, MANIFEST_SCHEMA_VERSION, MeshHeader, PixelFormat, StaticVertex,
    SubmeshRecord, TextureHeader, chunk, serialize_container,
};
use plana_asset::mesh_codec::PackedList;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;

const MANIFEST: &str = "cooked/asset_manifest.json";

#[derive(Default)]
struct SharedMemory {
    files: Mutex<BTreeMap<String, Vec<u8>>>,
    read_count: AtomicU32,
}

impl Files for SharedMemory {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        self.read_count.fetch_add(1, Ordering::Relaxed);
        let file = self.files.lock().unwrap().get(path).cloned();
        file.ok_or_else(|| Error::new(ErrorCode::NotFound, format!("file not found: '{path}'")))
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        self.set(path, text);
        Ok(())
    }
    fn list(&self, _: &str, _: &str) -> Vec<String> {
        Vec::new()
    }
}

impl SharedMemory {
    fn set(&self, path: &str, bytes: impl Into<Vec<u8>>) {
        let mut files = self.files.lock().unwrap();
        files.insert(path.to_owned(), bytes.into());
    }
}

/// An asset manager over cooked files in memory.
struct Cooked {
    files: Arc<SharedMemory>,
    assets: AssetManager,
}

impl Cooked {
    fn new() -> Self {
        let files = Arc::new(SharedMemory::default());
        let assets = AssetManager::new(files.clone());
        Self { files, assets }
    }

    /// Replaces the manifest by one with these keys and cooked files.
    fn load_routes(&self, routes: &[(&str, &str)]) {
        let mut assets = Json::object();
        for (key, path) in routes {
            assets.set(key, *path);
        }
        let manifest = json_object! {"schema_version": MANIFEST_SCHEMA_VERSION, "assets": assets};
        self.files.set(MANIFEST, manifest.to_compact_text());
        self.assets.load_manifest(MANIFEST).unwrap();
    }
}

const TEXTURE_HEADER: TextureHeader = TextureHeader {
    width: 4,
    height: 4,
    array_layers: 1,
    mip_levels: 1,
    pixel_format: PixelFormat::Rgba8Unorm,
    is_cubemap: 0,
    is_normal_map: 0,
    is_srgb: 0,
    is_opaque: 0,
    reserved: [0; 2],
};

fn container(kind: AssetKind, chunks: &[Chunk]) -> Vec<u8> {
    let source = Uuid::from_name("test");
    serialize_container(kind, source, chunks).unwrap().bytes
}

/// A mesh of triangles, whose parts a test can change before it is cooked.
struct TestMesh {
    header: MeshHeader,
    submesh: SubmeshRecord,
    vertices: Vec<StaticVertex>,
    indices: Vec<u32>,
}

impl TestMesh {
    fn new(triangles: u32) -> Self {
        let corners = triangles * 3;
        let mut submesh = SubmeshRecord {
            vertex_count: corners,
            ..SubmeshRecord::default()
        };
        submesh.lods[0] = LodSlice {
            index_count: corners,
            ..LodSlice::default()
        };
        Self {
            header: MeshHeader {
                total_vertex_count: corners,
                total_index_count: corners,
                submesh_count: 1,
                bounding_sphere: [0.0, 0.0, 0.0, 0.5],
                ..MeshHeader::default()
            },
            submesh,
            vertices: vec![StaticVertex::default(); corners as usize],
            indices: (0..corners).collect(),
        }
    }

    /// The file with these chunks behind its own.
    fn cook_with(&self, more: &[Chunk]) -> Vec<u8> {
        let vertices = PackedList::of_vertices(&self.vertices).unwrap();
        let indices = PackedList::of_triangles(&self.indices).unwrap();
        let own = [
            Chunk::new(chunk::MESH_HEADER, bytes_of(&self.header)),
            Chunk::new(chunk::SUBMESH_TABLE, bytes_of(&self.submesh)),
            vertices.chunk(chunk::VERTEX_BASE),
            indices.chunk(chunk::INDICES),
        ];
        let chunks: Vec<Chunk> = own.into_iter().chain(more.iter().copied()).collect();
        container(AssetKind::Mesh, &chunks)
    }

    fn cook(&self) -> Vec<u8> {
        self.cook_with(&[])
    }
}

/// Fails unless the result is an error that says `expected`.
#[track_caller]
fn assert_fails<T>(result: Result<T>, expected: &str) {
    let Err(error) = result else {
        panic!("expected an error with '{expected}'");
    };
    let text = error.to_string();
    assert!(text.contains(expected), "'{text}' lacks '{expected}'");
}
