//! The triangles of a mesh, a whole model or a builtin shape, for physics and navigation.

use plana_core::math::{Mat4, Vec3};

use crate::asset_manager::AssetManager;
use crate::builtin_primitives::build_builtin_mesh;
use crate::lease::Lease;
use crate::mesh::Mesh;

/// The triangles of the finest level.
#[derive(Debug, Default)]
pub struct MeshGeometry {
    pub leases: Vec<Lease<Mesh>>,
    /// Empty when the mesh could not be loaded.
    pub positions: Vec<Vec3>,
    pub indices: Vec<u32>,
}

impl MeshGeometry {
    /// The path names a builtin shape, a mesh or a whole model; only a builtin shape works without assets. Loads what is
    /// not loaded yet.
    pub fn load(assets: Option<&AssetManager>, path: &str) -> Self {
        let mut geometry = Self::default();
        if let Some(builtin) = build_builtin_mesh(path) {
            geometry.positions = builtin
                .vertices
                .iter()
                .map(|vertex| vertex.position)
                .collect();
            geometry.indices = builtin.indices;
            return geometry;
        }
        let Some(assets) = assets.filter(|_| !path.is_empty()) else {
            return geometry;
        };
        match assets.cooked_model(path) {
            Some(model) if !model.nodes.is_empty() => {
                for node in &model.nodes {
                    if let Some(mesh_path) = &node.mesh_path {
                        geometry.add(assets, mesh_path, &node.local_to_model);
                    }
                }
            }
            _ => geometry.add(assets, path, &Mat4::IDENTITY),
        }
        geometry
    }

    fn add(&mut self, assets: &AssetManager, path: &str, to_model: &Mat4) {
        let lease = assets.load_now::<Mesh>(path);
        if let Some(mesh) = lease.get() {
            let first_vertex = self.positions.len() as u32;
            let positions = mesh.vertices.iter().map(|vertex| vertex.position.into());
            self.positions
                .extend(positions.map(|position| to_model.transform_point3(position)));
            for submesh in &mesh.submeshes {
                let finest = &submesh.lods[0];
                let first = finest.first_index as usize;
                let indices = &mesh.indices[first..first + finest.index_count as usize];
                self.indices.extend(
                    indices
                        .iter()
                        .map(|index| first_vertex + submesh.base_vertex + index),
                );
            }
        }
        self.leases.push(lease);
    }
}
