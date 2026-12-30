//! The triangles of a mesh, a whole model or a builtin shape, for physics and navigation.

use std::ops::Range;

use plana_core::math::{Mat4, Vec3};

use crate::asset_manager::AssetManager;
use crate::builtin_primitives::build_builtin_mesh;
use crate::lease::Lease;
use crate::mesh::{Mesh, MeshCollision};

/// What one mesh of a model gives.
#[derive(Debug)]
pub struct GeometryPart {
    /// Of `MeshGeometry::indices`.
    pub indices: Range<usize>,
    pub collision: MeshCollision,
}

/// The triangles of the finest level.
#[derive(Debug, Default)]
pub struct MeshGeometry {
    pub leases: Vec<Lease<Mesh>>,
    /// Empty when the mesh could not be loaded.
    pub positions: Vec<Vec3>,
    pub indices: Vec<u32>,
    pub parts: Vec<GeometryPart>,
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
            geometry.parts.push(GeometryPart {
                indices: 0..builtin.indices.len(),
                collision: MeshCollision {
                    // All of them are convex.
                    hulls: vec![geometry.positions.clone()],
                    needs_triangles: false,
                },
            });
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

    /// A part that its matrix mirrors gets the corners of its triangles in the other order, so that its front stays its
    /// front.
    fn add(&mut self, assets: &AssetManager, path: &str, to_model: &Mat4) {
        let lease = assets.load_now::<Mesh>(path);
        if let Some(mesh) = lease.get() {
            let first_vertex = self.positions.len() as u32;
            let positions = mesh.vertices.iter().map(|vertex| vertex.position.into());
            self.positions
                .extend(positions.map(|position| to_model.transform_point3(position)));
            let first_index = self.indices.len();
            let is_mirrored = to_model.determinant() < 0.0;
            for submesh in &mesh.submeshes {
                let finest = &submesh.lods[0];
                let first = finest.first_index as usize;
                let indices = &mesh.indices[first..first + finest.index_count as usize];
                for corners in indices.as_chunks::<3>().0 {
                    let mut corners =
                        corners.map(|index| first_vertex + submesh.base_vertex + index);
                    if is_mirrored {
                        corners.swap(1, 2);
                    }
                    self.indices.extend(corners);
                }
            }
            let mut collision = mesh.collision.clone().unwrap_or_else(|| MeshCollision {
                hulls: Vec::new(),
                needs_triangles: true,
            });
            for corner in collision.hulls.iter_mut().flatten() {
                *corner = to_model.transform_point3(*corner);
            }
            self.parts.push(GeometryPart {
                indices: first_index..self.indices.len(),
                collision,
            });
        }
        self.leases.push(lease);
    }
}
