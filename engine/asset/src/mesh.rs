//! A mesh as it is loaded.

use std::sync::OnceLock;

use crate::format::{
    AssetKind, CollisionHeader, Container, ExtraVertex, MAX_MORPH_TARGETS, MeshEmission,
    MeshHeader, MorphDelta, MorphTargetRecord, SkinnedVertex, StaticVertex, SubmeshRecord, chunk,
    vertex_flag,
};
use crate::mesh_codec::{read_triangles, read_vertices};
use crate::metadata::{all_finite, name_at, read_string_list};
use crate::terrain::GroundIndex;
use crate::uv_stretch::meters_per_uv;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::Vec3;
use plana_core::uuid::Uuid;

/// The simple shape that physics uses instead of the triangles.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct MeshCollision {
    /// The corners of each convex hull.
    pub hulls: Vec<Vec<Vec3>>,
    /// A landscape, or a building to walk through: few hulls would close what is open, so what stands still collides
    /// with the triangles. The hull is for what moves.
    pub needs_triangles: bool,
}

impl MeshCollision {
    fn read(container: &Container) -> Result<Self> {
        let header: CollisionHeader = container.record(chunk::COLLISION_HEADER)?;
        let counts: Vec<u32> = container.array(chunk::COLLISION_HULLS, header.hull_count.into())?;
        let corners: Vec<[f32; 3]> =
            container.array(chunk::COLLISION_CORNERS, header.corner_count.into())?;
        let mut corners = corners.as_slice();
        let mut hulls = Vec::with_capacity(counts.len());
        for count in counts {
            let Some((hull, others)) = corners.split_at_checked(count as usize) else {
                bail!("a collision hull has more corners than there are");
            };
            if !hull.iter().all(|corner| all_finite(corner)) {
                bail!("a corner of a collision hull is not finite");
            }
            hulls.push(hull.iter().copied().map(Vec3::from).collect());
            corners = others;
        }
        Ok(Self {
            hulls,
            needs_triangles: header.needs_triangles != 0,
        })
    }
}

#[derive(Clone, Debug, Default)]
pub struct Mesh {
    pub logical_path: String,
    /// `None` for one that was not read from a cooked file.
    pub content_hash: Option<Uuid>,
    pub header: MeshHeader,
    pub submeshes: Vec<SubmeshRecord>,
    pub material_paths: Vec<String>,
    pub vertices: Vec<StaticVertex>,
    /// Empty, or one per vertex.
    pub extra_vertices: Vec<ExtraVertex>,
    /// Empty, or one per vertex.
    pub skin_vertices: Vec<SkinnedVertex>,
    pub morph_names: Vec<String>,
    pub default_morph_weights: Vec<f32>,
    /// The deltas of all vertices for the first target, then for the next.
    pub morph_deltas: Vec<MorphDelta>,
    pub indices: Vec<u32>,
    /// Of each submesh, as `uv_stretch::meters_per_uv`. Empty for a mesh that was not read from a cooked file.
    pub meters_per_uv: Vec<Option<f32>>,
    /// None when nothing glows.
    pub emission: Option<MeshEmission>,
    /// None for what is no model, such as a terrain: it collides with its triangles.
    pub collision: Option<MeshCollision>,
    /// Made when somebody first asks what is where on this ground.
    pub ground: OnceLock<GroundIndex>,
}

impl Mesh {
    pub fn has_colors(&self) -> bool {
        self.header.vertex_flags & vertex_flag::HAS_COLOR0 != 0
    }

    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::Mesh])?;
        let header: MeshHeader = container.record(chunk::MESH_HEADER)?;
        let vertex_count = u64::from(header.total_vertex_count);
        let has = |flag| header.vertex_flags & flag != 0;
        let mut mesh = Self {
            logical_path: logical_path.to_owned(),
            content_hash: Some(container.content_hash()),
            header,
            submeshes: container.array(chunk::SUBMESH_TABLE, header.submesh_count.into())?,
            vertices: read_vertices(&container, chunk::VERTEX_BASE, vertex_count)?,
            indices: read_triangles(&container, chunk::INDICES, header.total_index_count.into())?,
            ..Self::default()
        };
        if has(vertex_flag::HAS_EXTRA_STREAM) {
            mesh.extra_vertices = read_vertices(&container, chunk::VERTEX_EXTRA, vertex_count)?;
        }
        if has(vertex_flag::HAS_SKINNING) {
            mesh.skin_vertices = read_vertices(&container, chunk::VERTEX_SKIN, vertex_count)?;
        }
        if container.chunk(chunk::MESH_EMISSION).is_some() {
            mesh.emission = Some(container.record(chunk::MESH_EMISSION)?);
        }
        if container.chunk(chunk::COLLISION_HEADER).is_some() {
            mesh.collision = Some(MeshCollision::read(&container)?);
        }
        if !all_finite(&header.bounding_sphere) {
            bail!("the mesh bounds are not finite");
        }
        mesh.check_submeshes()?;
        let stretch = |submesh| mesh.measure_uv(submesh);
        mesh.meters_per_uv = mesh.submeshes.iter().map(stretch).collect();
        for skin in mesh
            .skin_vertices
            .iter_mut()
            .filter(|skin| skin.weights == [0; 4])
        {
            *skin = SkinnedVertex::default();
        }
        if has(vertex_flag::HAS_MORPH_TARGETS) {
            mesh.read_morph_targets(&container)?;
        }
        if let Some(paths) = container
            .chunk(chunk::MATERIAL_REF_TABLE)
            .filter(|bytes| !bytes.is_empty())
        {
            mesh.material_paths = read_string_list(paths, "MaterialSlots")?;
        }
        Ok(mesh)
    }

    fn measure_uv(&self, submesh: &SubmeshRecord) -> Option<f32> {
        let finest = &submesh.lods[0];
        let first = finest.first_index as usize;
        let indices = &self.indices[first..first + finest.index_count as usize];
        let corner = |index: u32| {
            let vertex = &self.vertices[(submesh.base_vertex + index) as usize];
            (vertex.position.into(), vertex.uv0.into())
        };
        let triangles = indices.as_chunks::<3>().0.iter();
        meters_per_uv(triangles.map(|corners| corners.map(corner)))
    }

    fn check_submeshes(&self) -> Result<()> {
        for submesh in &self.submeshes {
            let last_vertex = u64::from(submesh.base_vertex) + u64::from(submesh.vertex_count);
            let lods = submesh
                .lods
                .get(..submesh.lod_count as usize)
                .unwrap_or_default();
            if lods.is_empty()
                || last_vertex > self.header.total_vertex_count.into()
                || !all_finite(&submesh.bounding_sphere)
            {
                bail!("a submesh has a bad LOD count, vertex range or bounds");
            }
            for (level, slice) in lods.iter().enumerate() {
                let first = slice.first_index as usize;
                let indices = self
                    .indices
                    .get(first..first.saturating_add(slice.index_count as usize));
                let Some(indices) = indices.filter(|indices| indices.len().is_multiple_of(3))
                else {
                    bail!("submesh LOD {level} has a bad index range");
                };
                if let Some(index) = indices.iter().find(|&&index| index >= submesh.vertex_count) {
                    bail!(
                        "index {index} is past its submesh's {} vertices",
                        submesh.vertex_count
                    );
                }
            }
        }
        Ok(())
    }

    fn read_morph_targets(&mut self, container: &Container) -> Result<()> {
        let target_count = self.header.morph_target_count;
        if !(1..=MAX_MORPH_TARGETS).contains(&target_count) {
            bail!("morph target count is not 1..{MAX_MORPH_TARGETS}");
        }
        let targets: Vec<MorphTargetRecord> =
            container.array(chunk::MORPH_TARGET_TABLE, target_count.into())?;
        let delta_count = u64::from(target_count) * u64::from(self.header.total_vertex_count);
        self.morph_deltas = read_vertices(container, chunk::VERTEX_MORPH, delta_count)?;
        let names = container
            .chunk(chunk::MORPH_TARGET_NAMES)
            .unwrap_or_default();
        for target in &targets {
            self.default_morph_weights.push(target.default_weight);
            self.morph_names
                .push(name_at(names, target.name_offset, target.name_length));
        }
        let is_finite =
            |delta: &MorphDelta| all_finite(&delta.position) && all_finite(&delta.normal);
        if !all_finite(&self.default_morph_weights) || !self.morph_deltas.iter().all(is_finite) {
            bail!("a morph target weight or delta is not finite");
        }
        Ok(())
    }
}
