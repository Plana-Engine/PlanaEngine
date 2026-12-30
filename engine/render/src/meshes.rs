//! The cooked meshes that the GPU has.

use std::cmp::Reverse;
use std::ops::Range;
use std::sync::Arc;

use plana_asset::format::{
    ExtraVertex, MAX_MESH_LODS, MorphDelta, SkinnedVertex, StaticVertex, SubmeshRecord, vertex_flag,
};
use plana_asset::mesh::Mesh;
use plana_core::error::Result;
use plana_core::math::Vec3;
use plana_core::string_id::StringId;
use rustc_hash::FxHashMap;

use crate::geometry::{Geometry, LodRange, MeshPart, MorphPlace, Winding, reverse_triangles};
use crate::materials::MaterialTable;
use crate::textures::TextureTable;
use crate::uploads::{AssetInUse, LookedUp, Uploads};

/// Where a mesh lies in the lists of `Geometry`.
#[derive(Clone, Debug, Default)]
struct MeshPlaces {
    vertices: Range<u32>,
    indices: Range<u32>,
    /// The same triangles the other way round. Empty until something mirrored draws the mesh.
    reversed_indices: Range<u32>,
    extra_vertices: Range<u32>,
    skin_vertices: Range<u32>,
    morph_deltas: Range<u32>,
}

impl MeshPlaces {
    fn upload(uploads: &Uploads<'_>, geometry: &mut Geometry, mesh: &Mesh) -> Result<Self> {
        let gpu = uploads.gpu;
        let mut places = Self::default();
        let mut upload = || -> Result<()> {
            places.vertices = geometry.vertices.upload(gpu, &mesh.vertices)?;
            places.indices = geometry.indices.upload(gpu, &mesh.indices)?;
            places.extra_vertices = geometry.extra_vertices.upload(gpu, &mesh.extra_vertices)?;
            places.skin_vertices = geometry.skin_vertices.upload(gpu, &mesh.skin_vertices)?;
            places.morph_deltas = geometry.morph_deltas.upload(gpu, &mesh.morph_deltas)?;
            Ok(())
        };
        if let Err(error) = upload() {
            places.free(geometry);
            return Err(error);
        }
        Ok(places)
    }

    fn free(self, geometry: &mut Geometry) {
        geometry.vertices.free(self.vertices);
        geometry.indices.free(self.indices);
        geometry.indices.free(self.reversed_indices);
        geometry.extra_vertices.free(self.extra_vertices);
        geometry.skin_vertices.free(self.skin_vertices);
        geometry.morph_deltas.free(self.morph_deltas);
    }

    fn bytes(&self) -> u64 {
        let lists = [
            (&self.vertices, size_of::<StaticVertex>()),
            (&self.indices, size_of::<u32>()),
            (&self.reversed_indices, size_of::<u32>()),
            (&self.extra_vertices, size_of::<ExtraVertex>()),
            (&self.skin_vertices, size_of::<SkinnedVertex>()),
            (&self.morph_deltas, size_of::<MorphDelta>()),
        ];
        let bytes = lists.map(|(places, element_bytes)| places.len() * element_bytes);
        bytes.iter().sum::<usize>() as u64
    }

    fn part(&self, mesh: &Mesh, submesh_index: usize) -> MeshPart {
        let submesh = &mesh.submeshes[submesh_index];
        let sides = Vec3::from(submesh.bounds_max) - Vec3::from(submesh.bounds_min);
        let longest_side_m = sides.x.max(sides.y).max(sides.z);
        let lod_count = submesh.lod_count.clamp(1, MAX_MESH_LODS as u32) as usize;
        let lods = std::array::from_fn(|level| {
            let lod = submesh.lods[level.min(lod_count - 1)];
            let triangles = lod.first_index as usize..(lod.first_index + lod.index_count) as usize;
            let last_vertex = mesh.indices[triangles].iter().max();
            LodRange {
                first_index: self.indices.start + lod.first_index,
                index_count: lod.index_count,
                simplify_error_m: lod.simplify_error_relative * longest_side_m,
                vertex_count: last_vertex.map_or(0, |last| last + 1),
            }
        });
        let (center, radius_m) = bounding_sphere(mesh, submesh);
        let past_center = |corner: [f32; 3]| (Vec3::from(corner) - center).abs();
        MeshPart {
            lods,
            lod_count,
            base_vertex: self.vertices.start + submesh.base_vertex,
            extra_vertex_base: self.extra_vertices.start + submesh.base_vertex,
            skin_vertex_base: self.skin_vertices.start + submesh.base_vertex,
            morph: MorphPlace {
                delta_base: self.morph_deltas.start + submesh.base_vertex,
                vertex_stride: self.vertices.len() as u32,
                target_count: if mesh.morph_deltas.is_empty() {
                    0
                } else {
                    mesh.header.morph_target_count
                },
            },
            vertex_flags: mesh.header.vertex_flags,
            material_index: submesh.material_slot,
            center,
            radius_m,
            half_sides: past_center(submesh.bounds_min).max(past_center(submesh.bounds_max)),
            meters_per_uv: mesh.meters_per_uv.get(submesh_index).copied().flatten(),
        }
    }
}

/// Bones carry a part anywhere in the mesh, so then the whole mesh counts.
fn bounding_sphere(mesh: &Mesh, submesh: &SubmeshRecord) -> (Vec3, f32) {
    let sphere = |[x, y, z, radius]: [f32; 4]| (Vec3::new(x, y, z), radius);
    let (own_center, own_radius) = sphere(submesh.bounding_sphere);
    if mesh.header.vertex_flags & vertex_flag::HAS_SKINNING == 0 {
        return (own_center, own_radius.max(0.01));
    }
    let (center, radius) = sphere(mesh.header.bounding_sphere);
    (center, (radius * 1.1).max(0.5).max(own_radius))
}

struct UploadedMesh {
    places: MeshPlaces,
    /// With the material slot in place of the material.
    parts: Vec<MeshPart>,
    mesh: Arc<Mesh>,
}

/// The parts with their materials.
struct DrawnParts {
    looked_up: LookedUp,
    parts: Arc<[MeshPart]>,
}

struct CachedMesh {
    asset: AssetInUse<Mesh>,
    uploaded: Option<UploadedMesh>,
    /// By the material in place of its own, and the winding.
    drawn: FxHashMap<(Option<StringId>, Winding), DrawnParts>,
    looked_up: LookedUp,
    last_use: u64,
}

/// A cooked mesh as this frame draws it.
#[derive(Clone)]
pub struct DrawnMesh {
    pub parts: Arc<[MeshPart]>,
    /// The CPU's copy, for the names and weights of the morph targets.
    pub mesh: Arc<Mesh>,
}

impl DrawnMesh {
    pub fn has_morph_targets(&self) -> bool {
        !self.mesh.morph_deltas.is_empty()
    }
}

/// What a mesh takes on the GPU.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct MeshSize {
    pub path: StringId,
    pub vertices: u32,
    /// Of its finest level of detail.
    pub triangles: u32,
    /// With all its levels of detail.
    pub bytes: u64,
}

#[derive(Default)]
pub struct MeshCache {
    meshes: FxHashMap<StringId, CachedMesh>,
}

/// Where the parts of a mesh go and what their materials come from.
pub struct MeshTargets<'a> {
    pub geometry: &'a mut Geometry,
    pub materials: &'a mut MaterialTable,
    pub textures: &'a mut TextureTable,
}

impl MeshCache {
    pub fn count(&self) -> usize {
        self.meshes.len()
    }

    /// Those that take the most memory, the largest first.
    pub fn largest(&self, most: usize) -> Vec<MeshSize> {
        let uploaded = self.meshes.iter();
        let uploaded =
            uploaded.filter_map(|(path, cached)| Some((path, cached.uploaded.as_ref()?)));
        let mut sizes: Vec<_> = uploaded
            .map(|(&path, uploaded)| {
                let finest = uploaded.parts.iter().map(|part| part.lods[0].index_count);
                MeshSize {
                    path,
                    vertices: uploaded.places.vertices.len() as u32,
                    triangles: finest.sum::<u32>() / 3,
                    bytes: uploaded.places.bytes(),
                }
            })
            .collect();
        sizes.sort_unstable_by_key(|size| (Reverse(size.bytes), size.path.text()));
        sizes.truncate(most);
        sizes
    }

    /// None while nothing of the mesh is on the GPU. A mesh whose file changed is drawn as it was until the new one is
    /// there.
    pub fn draw(
        &mut self,
        uploads: &mut Uploads<'_>,
        targets: &mut MeshTargets<'_>,
        path: StringId,
        material: Option<StringId>,
        winding: Winding,
        (frame, use_mark): (u64, u64),
    ) -> Option<DrawnMesh> {
        let cached = self.meshes.entry(path).or_insert_with(|| CachedMesh {
            asset: AssetInUse::new(uploads.assets, path.text()),
            uploaded: None,
            drawn: FxHashMap::default(),
            looked_up: LookedUp::default(),
            last_use: use_mark,
        });
        let looked_up = LookedUp::at(frame, uploads.urgency);
        if !cached.looked_up.is_enough_for(frame, uploads.urgency) {
            cached.looked_up = looked_up;
            cached.last_use = use_mark;
            cached.asset.update(uploads, path.text());
            cached.upload(uploads, targets.geometry);
        }
        let parts = if let Some(drawn) = cached.drawn.get_mut(&(material, winding)) {
            if !drawn.looked_up.is_enough_for(frame, uploads.urgency) {
                drawn.looked_up = looked_up;
                for part in &*drawn.parts {
                    targets
                        .materials
                        .refresh(uploads, targets.textures, part.material_index);
                }
            }
            Arc::clone(&drawn.parts)
        } else {
            let parts = cached.resolve(uploads, targets, material, winding)?;
            let drawn = DrawnParts {
                looked_up,
                parts: Arc::clone(&parts),
            };
            cached.drawn.insert((material, winding), drawn);
            parts
        };
        let uploaded = cached.uploaded.as_ref()?;
        Some(DrawnMesh {
            parts,
            mesh: Arc::clone(&uploaded.mesh),
        })
    }

    /// They can come back at any time.
    pub fn free(&mut self, geometry: &mut Geometry, meshes: &[StringId]) {
        let freed = meshes.iter().filter_map(|mesh| self.meshes.remove(mesh));
        for uploaded in freed.filter_map(|cached| cached.uploaded) {
            uploaded.places.free(geometry);
        }
    }

    /// Frees what no frame has drawn since the mark, apart from what `is_kept` names. Tells the materials of the
    /// others.
    pub fn free_unused(
        &mut self,
        geometry: &mut Geometry,
        use_mark: u64,
        is_kept: impl Fn(&str) -> bool,
        mut keep_material: impl FnMut(&str),
    ) -> usize {
        let before = self.meshes.len();
        self.meshes.retain(|path, cached| {
            let stays = cached.last_use == use_mark || is_kept(path.text());
            let uploaded = cached.uploaded.as_ref();
            // The places of their materials may go to others.
            cached.drawn.clear();
            if stays {
                let materials = uploaded.iter().flat_map(|mesh| &mesh.mesh.material_paths);
                materials.for_each(|path| keep_material(path));
            } else if let Some(uploaded) = cached.uploaded.take() {
                uploaded.places.free(geometry);
            }
            stays
        });
        before - self.meshes.len()
    }
}

impl CachedMesh {
    fn upload(&mut self, uploads: &mut Uploads<'_>, geometry: &mut Geometry) {
        if self.asset.is_uploaded {
            return;
        }
        let Some(mesh) = self.asset.get().cloned() else {
            return;
        };
        let bytes = size_of_val(&mesh.vertices[..])
            + size_of_val(&mesh.indices[..])
            + size_of_val(&mesh.extra_vertices[..])
            + size_of_val(&mesh.skin_vertices[..])
            + size_of_val(&mesh.morph_deltas[..]);
        if mesh.vertices.is_empty() || mesh.indices.is_empty() || !uploads.take(bytes) {
            return;
        }
        // Even if it fails: the next frame has no more room than this one.
        self.asset.is_uploaded = true;
        match MeshPlaces::upload(uploads, geometry, &mesh) {
            Ok(places) => {
                let parts = (0..mesh.submeshes.len()).map(|index| places.part(&mesh, index));
                let uploaded = UploadedMesh {
                    parts: parts.collect(),
                    places,
                    mesh,
                };
                self.drawn.clear();
                if let Some(old) = self.uploaded.replace(uploaded) {
                    old.places.free(geometry);
                }
            }
            Err(error) => log::error!("The mesh '{}' is not drawn: {error}", mesh.logical_path),
        }
    }

    fn resolve(
        &mut self,
        uploads: &mut Uploads<'_>,
        targets: &mut MeshTargets<'_>,
        material: Option<StringId>,
        winding: Winding,
    ) -> Option<Arc<[MeshPart]>> {
        let UploadedMesh {
            places,
            parts,
            mesh,
        } = self.uploaded.as_mut()?;
        if winding == Winding::Reversed && places.reversed_indices.is_empty() {
            if !uploads.take(size_of_val(&mesh.indices[..])) {
                return None;
            }
            let reversed = reverse_triangles(&mesh.indices);
            let indices = &mut targets.geometry.indices;
            places.reversed_indices = indices
                .upload(uploads.gpu, &reversed)
                .inspect_err(|error| log::error!("'{}': {error}", mesh.logical_path))
                .ok()?;
        }
        let resolve_part = |part: &MeshPart| {
            let mut part = match winding {
                Winding::AsCooked => *part,
                Winding::Reversed => {
                    part.with_indices_moved(&places.indices, &places.reversed_indices)
                }
            };
            let own = mesh.material_paths.get(part.material_index as usize);
            let path = material.map(StringId::text).or(own.map(String::as_str));
            part.material_index =
                targets
                    .materials
                    .find_or_load(uploads, targets.textures, path.unwrap_or_default());
            part
        };
        Some(parts.iter().map(resolve_part).collect())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_part_knows_how_many_vertices_its_triangles_use_even_when_nothing_deforms_it() {
        let mut submesh = SubmeshRecord::default();
        submesh.lods[0].index_count = 6;
        let mesh = Mesh {
            indices: vec![0, 1, 2, 2, 1, 3],
            submeshes: vec![submesh],
            ..Mesh::default()
        };
        let part = MeshPlaces::default().part(&mesh, 0);
        assert_eq!(part.lods[0].vertex_count, 4);
    }
}
