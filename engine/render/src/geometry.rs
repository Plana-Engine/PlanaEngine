//! The vertices and triangles of all meshes, in one buffer each, so that the GPU can choose the draws.

use std::ops::Range;

use plana_asset::builtin_primitives::{BUILTIN_MESH_PATHS, PrimitiveVertex, build_builtin_mesh};
use plana_asset::format::{ExtraVertex, MAX_MESH_LODS, MorphDelta, SkinnedVertex, StaticVertex};
use plana_asset::uv_stretch::meters_per_uv;
use plana_core::error::Result;
use plana_core::math::Vec3;
use plana_rhi::{Gpu, MeshBuffers, RayTracing, wgpu};

use crate::arena::{Arena, BufferFill};
use crate::gpu_types::{SEA_GRID_CIRCLES, SEA_GRID_SPOKES};
use crate::materials::BuiltinMaterial;
use crate::passes::snow_mesh;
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
const TANGENT_BYTE: u64 = 16;
const UV_BYTE: u64 = 20;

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
    attribute(1, NORMAL_BYTE, wgpu::VertexFormat::Uint32),
    attribute(2, TANGENT_BYTE, wgpu::VertexFormat::Uint32),
    attribute(3, UV_BYTE, wgpu::VertexFormat::Float32x2),
]);

/// As ShadowDepth.slang reads a vertex.
pub const SHADOW_VERTICES: wgpu::VertexBufferLayout<'static> = vertex_layout(&[
    attribute(0, POSITION_BYTE, wgpu::VertexFormat::Float32x3),
    attribute(1, UV_BYTE, wgpu::VertexFormat::Float32x2),
    attribute(2, NORMAL_BYTE, wgpu::VertexFormat::Uint32),
]);

/// Which way round the triangles of a mesh are drawn. A transform that mirrors turns them over, so it needs `Reversed`
/// to show the outside.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Winding {
    AsCooked,
    Reversed,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct LodRange {
    pub first_index: u32,
    pub index_count: u32,
    /// How far this level strays from the full mesh.
    pub simplify_error_m: f32,
    /// How many vertices this level uses. They come before those that only finer levels use.
    pub vertex_count: u32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct MorphPlace {
    pub delta_base: u32,
    /// From one target to the next.
    pub vertex_stride: u32,
    pub target_count: u32,
}

/// Triangles with one material, with their place in the shared buffers.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MeshPart {
    /// From fine to coarse.
    pub lods: [LodRange; MAX_MESH_LODS],
    pub lod_count: usize,
    pub base_vertex: u32,
    pub extra_vertex_base: u32,
    pub skin_vertex_base: u32,
    pub morph: MorphPlace,
    /// Of `plana_asset::format::vertex_flag`.
    pub vertex_flags: u32,
    pub material_index: u32,
    /// Around the vertices, in the space of the mesh.
    pub center: Vec3,
    pub radius_m: f32,
    /// Of the box around the same center.
    pub half_sides: Vec3,
    /// How many meters a texture reaches from one edge to the other. `None` when that is not known.
    pub meters_per_uv: Option<f32>,
}

impl MeshPart {
    pub fn lods(&self) -> &[LodRange] {
        &self.lods[..self.lod_count]
    }

    /// The same part drawn from a copy of its indices.
    pub fn with_indices_moved(mut self, from: &Range<u32>, to: &Range<u32>) -> Self {
        for lod in &mut self.lods {
            lod.first_index = lod.first_index - from.start + to.start;
        }
        self
    }
}

pub fn reverse_triangles(indices: &[u32]) -> Vec<u32> {
    let mut reversed = indices.to_vec();
    for corners in reversed.as_chunks_mut::<3>().0 {
        corners.swap(1, 2);
    }
    reversed
}

/// From the outer circles to the inner ones, so that near waves are drawn over the ones behind them.
fn sea_grid_indices() -> Vec<u32> {
    let quads = (1..SEA_GRID_CIRCLES)
        .rev()
        .flat_map(|circle| (0..SEA_GRID_SPOKES).map(move |spoke| (circle, spoke)));
    quads
        .flat_map(|(circle, spoke)| {
            let next_spoke = (spoke + 1) % SEA_GRID_SPOKES;
            let outer = circle * SEA_GRID_SPOKES;
            let inner = outer - SEA_GRID_SPOKES;
            [
                outer + spoke,
                inner + spoke,
                outer + next_spoke,
                outer + next_spoke,
                inner + spoke,
                inner + next_spoke,
            ]
        })
        .collect()
}

pub struct Geometry {
    pub vertices: Arena<StaticVertex>,
    pub indices: Arena<u32>,
    pub extra_vertices: Arena<ExtraVertex>,
    pub skin_vertices: Arena<SkinnedVertex>,
    pub morph_deltas: Arena<MorphDelta>,
    builtin: [MeshPart; BuiltinMesh::ALL.len()],
    builtin_indices: Range<u32>,
    builtin_reversed: Range<u32>,
    /// Made when a scene has a sea for the first time.
    sea_grid: Option<MeshPart>,
    /// The same for snow on a terrain.
    snow_grid: Option<MeshPart>,
}

impl Geometry {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        const RADII_M: [f32; BuiltinMesh::ALL.len()] = [0.9, 0.6, 0.75, 1.05, 0.75, 0.75, 0.9];
        let mut made_vertices = Vec::new();
        let mut made_indices = Vec::new();
        let builtin = std::array::from_fn(|kind| {
            let mesh = build_builtin_mesh(BUILTIN_MESH_PATHS[kind]).unwrap_or_default();
            let lod = LodRange {
                first_index: made_indices.len() as u32,
                index_count: mesh.indices.len() as u32,
                simplify_error_m: 0.0,
                vertex_count: mesh.vertices.len() as u32,
            };
            let part = MeshPart {
                lods: [lod; MAX_MESH_LODS],
                lod_count: 1,
                base_vertex: made_vertices.len() as u32,
                extra_vertex_base: 0,
                skin_vertex_base: 0,
                morph: MorphPlace::default(),
                vertex_flags: 0,
                material_index: BuiltinMaterial::Checker as u32,
                center: Vec3::ZERO,
                radius_m: RADII_M[kind],
                half_sides: mesh
                    .vertices
                    .iter()
                    .fold(Vec3::ZERO, |sides, vertex| sides.max(vertex.position.abs())),
                meters_per_uv: meters_per_uv(mesh.indices.as_chunks::<3>().0.iter().map(
                    |corners| {
                        corners.map(|index| {
                            let vertex = &mesh.vertices[index as usize];
                            (vertex.position, vertex.uv)
                        })
                    },
                )),
            };
            made_vertices.extend(mesh.vertices.iter().map(PrimitiveVertex::packed));
            made_indices.extend(mesh.indices);
            part
        });

        let none = wgpu::BufferUsages::empty();
        let rays = if gpu.ray_tracing == RayTracing::Supported {
            wgpu::BufferUsages::BLAS_INPUT
        } else {
            none
        };
        let mut vertices = Arena::new(gpu, "vertices", wgpu::BufferUsages::VERTEX | rays, 262_144);
        let mut indices = Arena::new(gpu, "indices", wgpu::BufferUsages::INDEX | rays, 1_048_576);
        // They stay at the start, as they are the first in the lists and never leave.
        vertices.upload(gpu, &made_vertices)?;
        Ok(Self {
            builtin,
            builtin_indices: indices.upload(gpu, &made_indices)?,
            builtin_reversed: indices.upload(gpu, &reverse_triangles(&made_indices))?,
            vertices,
            indices,
            extra_vertices: Arena::new(gpu, "extra vertices", none, 65_536),
            skin_vertices: Arena::new(gpu, "skin vertices", none, 65_536),
            morph_deltas: Arena::new(gpu, "morph deltas", none, 65_536),
            sea_grid: None,
            snow_grid: None,
        })
    }

    /// Returns the places among the indices where other meshes may lie from now on.
    #[must_use = "a ray mesh made of these triangles would be taken for that of the next mesh there"]
    pub fn begin_frame(&mut self, gpu: &Gpu) -> Vec<Range<u32>> {
        self.vertices.begin_frame(gpu);
        self.extra_vertices.begin_frame(gpu);
        self.skin_vertices.begin_frame(gpu);
        self.morph_deltas.begin_frame(gpu);
        self.indices.begin_frame(gpu)
    }

    pub fn leave_room(&mut self, gpu: &Gpu, times_used: f64) {
        self.vertices.leave_room(gpu, times_used);
        self.extra_vertices.leave_room(gpu, times_used);
        self.skin_vertices.leave_room(gpu, times_used);
        self.morph_deltas.leave_room(gpu, times_used);
        self.indices.leave_room(gpu, times_used);
    }

    pub fn fills(&self, gpu: &Gpu) -> [BufferFill; 5] {
        [
            self.vertices.fill(gpu),
            self.indices.fill(gpu),
            self.extra_vertices.fill(gpu),
            self.skin_vertices.fill(gpu),
            self.morph_deltas.fill(gpu),
        ]
    }

    pub fn builtin(&self, mesh: BuiltinMesh, winding: Winding) -> MeshPart {
        let part = self.builtin[mesh as usize];
        match winding {
            Winding::AsCooked => part,
            Winding::Reversed => {
                part.with_indices_moved(&self.builtin_indices, &self.builtin_reversed)
            }
        }
    }

    /// The triangles of the sea. Its vertices are made anew for each frame.
    pub fn sea_grid(&mut self, gpu: &Gpu) -> Result<MeshPart> {
        if let Some(part) = self.sea_grid {
            return Ok(part);
        }
        let vertex_count = SEA_GRID_CIRCLES * SEA_GRID_SPOKES;
        let part = self.upload_grid(gpu, &sea_grid_indices(), vertex_count)?;
        Ok(*self.sea_grid.insert(part))
    }

    /// The same for the snow around the camera.
    pub fn snow_grid(&mut self, gpu: &Gpu) -> Result<MeshPart> {
        if let Some(part) = self.snow_grid {
            return Ok(part);
        }
        let part = self.upload_grid(gpu, &snow_mesh::grid_indices(), snow_mesh::VERTEX_COUNT)?;
        Ok(*self.snow_grid.insert(part))
    }

    fn upload_grid(&mut self, gpu: &Gpu, indices: &[u32], vertex_count: u32) -> Result<MeshPart> {
        let indices = self.indices.upload(gpu, indices)?;
        let lod = LodRange {
            first_index: indices.start,
            index_count: indices.len() as u32,
            simplify_error_m: 0.0,
            vertex_count,
        };
        Ok(MeshPart {
            lods: [lod; MAX_MESH_LODS],
            lod_count: 1,
            base_vertex: 0,
            extra_vertex_base: 0,
            skin_vertex_base: 0,
            morph: MorphPlace::default(),
            vertex_flags: 0,
            material_index: BuiltinMaterial::Solid as u32,
            center: Vec3::ZERO,
            radius_m: 0.0,
            half_sides: Vec3::ZERO,
            meters_per_uv: None,
        })
    }

    pub fn mesh_buffers(&self) -> MeshBuffers<'_> {
        MeshBuffers {
            vertices: &self.vertices.buffer,
            vertex_bytes: STATIC_VERTEX_BYTES,
            indices: &self.indices.buffer,
        }
    }

    pub fn set_on(&self, pass: &mut wgpu::RenderPass<'_>) {
        pass.set_vertex_buffer(0, self.vertices.buffer.slice(..));
        pass.set_index_buffer(self.indices.buffer.slice(..), wgpu::IndexFormat::Uint32);
    }
}
