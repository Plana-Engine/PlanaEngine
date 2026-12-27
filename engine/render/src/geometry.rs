//! The vertices and triangles of all meshes, in one buffer each, so that the GPU can choose the draws.

use plana_asset::builtin_primitives::{BUILTIN_MESH_PATHS, build_builtin_mesh};
use plana_asset::format::StaticVertex;
use plana_core::math::Vec3;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, MeshBuffers, RayTracing, StorageBuffer};

use crate::scene::BuiltinMesh;

pub const STATIC_VERTEX_BYTES: u64 = size_of::<StaticVertex>() as u64;

const fn attribute(
    shader_location: u32,
    offset: u64,
    format: wgpu::VertexFormat,
) -> wgpu::VertexAttribute {
    wgpu::VertexAttribute {
        format,
        offset,
        shader_location,
    }
}

const POSITION_BYTE: u64 = 0;
const NORMAL_BYTE: u64 = 12;
const TANGENT_BYTE: u64 = 24;
const UV_BYTE: u64 = 40;

const fn vertex_layout(attributes: &[wgpu::VertexAttribute]) -> wgpu::VertexBufferLayout<'_> {
    wgpu::VertexBufferLayout {
        array_stride: STATIC_VERTEX_BYTES,
        step_mode: wgpu::VertexStepMode::Vertex,
        attributes,
    }
}

/// As PbrLit.slang reads a vertex.
pub const SURFACE_VERTICES: wgpu::VertexBufferLayout<'static> = vertex_layout(&[
    attribute(0, POSITION_BYTE, wgpu::VertexFormat::Float32x3),
    attribute(1, NORMAL_BYTE, wgpu::VertexFormat::Float32x3),
    attribute(2, TANGENT_BYTE, wgpu::VertexFormat::Float32x4),
    attribute(3, UV_BYTE, wgpu::VertexFormat::Float32x2),
]);

/// As ShadowDepth.slang reads a vertex.
pub const SHADOW_VERTICES: wgpu::VertexBufferLayout<'static> = vertex_layout(&[
    attribute(0, POSITION_BYTE, wgpu::VertexFormat::Float32x3),
    attribute(1, UV_BYTE, wgpu::VertexFormat::Float32x2),
    attribute(2, NORMAL_BYTE, wgpu::VertexFormat::Float32x3),
]);

/// Which way round the triangles of a mesh are drawn. A transform that mirrors turns them over, so it needs `Reversed`
/// to show the outside.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Winding {
    AsCooked,
    Reversed,
}

/// Triangles that are drawn together, with their place in the shared buffers.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MeshPart {
    pub first_index: u32,
    pub index_count: u32,
    pub base_vertex: i32,
    /// Around the vertices, in the space of the mesh.
    pub center: Vec3,
    pub radius_m: f32,
}

pub struct Geometry {
    vertices: StorageBuffer<StaticVertex>,
    indices: StorageBuffer<u32>,
    builtin: [MeshPart; BuiltinMesh::ALL.len()],
    builtin_index_count: u32,
}

impl Geometry {
    pub fn new(gpu: &Gpu) -> Self {
        const RADII_M: [f32; BuiltinMesh::ALL.len()] = [0.9, 0.6, 0.75, 1.05, 0.75, 0.75, 0.9];
        let mut vertices = Vec::new();
        let mut indices = Vec::new();
        let builtin = std::array::from_fn(|kind| {
            let mesh = build_builtin_mesh(BUILTIN_MESH_PATHS[kind]).unwrap_or_default();
            let part = MeshPart {
                first_index: indices.len() as u32,
                index_count: mesh.indices.len() as u32,
                base_vertex: vertices.len() as i32,
                center: Vec3::ZERO,
                radius_m: RADII_M[kind],
            };
            vertices.extend(mesh.vertices.iter().map(|vertex| {
                let normal = vertex.normal.normalize();
                let axis = if normal.y.abs() < 0.99 {
                    Vec3::UP
                } else {
                    Vec3::RIGHT
                };
                StaticVertex {
                    position: vertex.position.to_array(),
                    normal: normal.to_array(),
                    tangent: axis.cross(normal).normalize().extend(1.0).to_array(),
                    uv0: vertex.uv.to_array(),
                }
            }));
            indices.extend(mesh.indices);
            part
        });
        let builtin_index_count = indices.len() as u32;
        let reversed: Vec<u32> = indices
            .as_chunks::<3>()
            .0
            .iter()
            .flat_map(|corner| [corner[0], corner[2], corner[1]])
            .collect();
        indices.extend(reversed);

        let traced = match gpu.ray_tracing {
            RayTracing::Supported => wgpu::BufferUsages::BLAS_INPUT,
            RayTracing::Unsupported => wgpu::BufferUsages::empty(),
        };
        let mut geometry = Self {
            vertices: StorageBuffer::with_usage(
                gpu,
                "vertices",
                wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::STORAGE | traced,
            ),
            indices: StorageBuffer::with_usage(
                gpu,
                "indices",
                wgpu::BufferUsages::INDEX | wgpu::BufferUsages::STORAGE | traced,
            ),
            builtin,
            builtin_index_count,
        };
        geometry.vertices.write(gpu, &vertices);
        geometry.indices.write(gpu, &indices);
        geometry
    }

    pub fn builtin(&self, mesh: BuiltinMesh, winding: Winding) -> MeshPart {
        let mut part = self.builtin[mesh as usize];
        if winding == Winding::Reversed {
            part.first_index += self.builtin_index_count;
        }
        part
    }

    pub fn mesh_buffers(&self) -> MeshBuffers<'_> {
        MeshBuffers {
            vertices: &self.vertices.buffer,
            vertex_bytes: STATIC_VERTEX_BYTES,
            indices: &self.indices.buffer,
        }
    }

    pub fn vertex_count(&self) -> u32 {
        (self.vertices.buffer.size() / STATIC_VERTEX_BYTES) as u32
    }

    pub fn set_on(&self, pass: &mut wgpu::RenderPass<'_>) {
        pass.set_vertex_buffer(0, self.vertices.buffer.slice(..));
        pass.set_index_buffer(self.indices.buffer.slice(..), wgpu::IndexFormat::Uint32);
    }
}
