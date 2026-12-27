//! Cooks one mesh: merges equal vertices, orders them for the GPU, and makes the simplified levels.

use std::collections::HashMap;

use crate::format::{
    self, AssetKind, Chunk, Cooked, ExtraVertex, LodSlice, MAX_MESH_LODS, MAX_MORPH_TARGETS,
    MeshEmission, MeshHeader, MorphDelta, MorphTargetRecord, SkinnedVertex, StaticVertex,
    SubmeshRecord, chunk, content_hash, vertex_flag,
};
use meshopt::{SimplifyOptions, TangentOptions, VertexDataAdapter, VertexStream};
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{DVec3, Vec3, max, min, safe_normalize};
use plana_core::uuid::Uuid;

#[derive(Clone, Copy, Debug, Default)]
pub struct Submesh {
    pub first_index: u32,
    pub index_count: u32,
    pub material_slot: u32,
    /// The file has no tangents for these triangles, so the cook makes them.
    pub needs_tangents: bool,
}

#[derive(Clone, Default)]
pub struct RawMesh {
    pub vertices: Vec<StaticVertex>,
    pub extra_vertices: Vec<ExtraVertex>,
    pub skin_vertices: Vec<SkinnedVertex>,
    pub morph_names: Vec<String>,
    pub default_morph_weights: Vec<f32>,
    /// The deltas of all vertices for the first target, then for the next.
    pub morph_deltas: Vec<MorphDelta>,
    pub vertex_flags: u32,
    pub indices: Vec<u32>,
    pub submeshes: Vec<Submesh>,
    pub material_paths: Vec<String>,
    pub emission: MeshEmission,
}

struct Bounds {
    min: [f32; 3],
    max: [f32; 3],
    sphere: [f32; 4],
}

fn bounds_of(vertices: &[StaticVertex], indices: impl Iterator<Item = u32> + Clone) -> Bounds {
    if vertices.is_empty() || indices.clone().next().is_none() {
        return Bounds {
            min: [0.0; 3],
            max: [0.0; 3],
            sphere: [0.0, 0.0, 0.0, 0.01],
        };
    }
    let points = indices
        .filter_map(|index| vertices.get(index as usize))
        .map(|vertex| Vec3::from(vertex.position));
    let mut min_point = Vec3::splat(f32::MAX);
    let mut max_point = Vec3::splat(f32::MIN);
    for point in points.clone() {
        min_point = min_point.min(point);
        max_point = max_point.max(point);
    }
    let center = (min_point + max_point) * 0.5;
    let mut max_distance_squared = 1e-6;
    for point in points {
        let from_center = point - center;
        max_distance_squared = max(max_distance_squared, from_center.dot(from_center));
    }
    Bounds {
        min: min_point.to_array(),
        max: max_point.to_array(),
        sphere: [center.x, center.y, center.z, max_distance_squared.sqrt()],
    }
}

pub fn encode_octahedral_normal(normal: Vec3) -> u32 {
    let mut n = safe_normalize(normal, Vec3::UP);
    let absolute_sum = n.x.abs() + n.y.abs() + n.z.abs();
    n /= max(absolute_sum, 1e-8);
    let mut oct = [n.x, n.y];
    if n.z < 0.0 {
        let sign_x = if oct[0] >= 0.0 { 1.0 } else { -1.0 };
        let sign_y = if oct[1] >= 0.0 { 1.0 } else { -1.0 };
        oct = [(1.0 - n.y.abs()) * sign_x, (1.0 - n.x.abs()) * sign_y];
    }
    let to_unorm16 =
        |value: f32| ((value * 0.5 + 0.5).clamp(0.0, 1.0) * 65535.0).round() as u32 & 0xFFFF;
    to_unorm16(oct[0]) | (to_unorm16(oct[1]) << 16)
}

pub fn decode_octahedral_normal(packed: u32) -> Vec3 {
    let x = ((packed & 0xFFFF) as f32 / 65535.0) * 2.0 - 1.0;
    let y = (((packed >> 16) & 0xFFFF) as f32 / 65535.0) * 2.0 - 1.0;
    let mut n = Vec3::new(x, y, 1.0 - x.abs() - y.abs());
    let fold = max(x.abs() + y.abs() - 1.0, 0.0);
    n.x += if n.x >= 0.0 { -fold } else { fold };
    n.y += if n.y >= 0.0 { -fold } else { fold };
    n.normalize()
}

struct WeldedVertices {
    weld_of_vertex: Vec<u32>,
    weld_count: u32,
}

/// Vertices in the same hundredth of a millimeter are one.
fn weld_by_position(vertices: &[StaticVertex]) -> WeldedVertices {
    const STEPS_PER_METER: f64 = 1.0e5;
    let quantize = |coordinate: f32| (f64::from(coordinate) * STEPS_PER_METER).round() as i64;
    let mut weld_count = 0;
    let mut weld_at = HashMap::with_capacity(vertices.len());
    let weld_of_vertex = vertices
        .iter()
        .map(|vertex| {
            *weld_at
                .entry(vertex.position.map(quantize))
                .or_insert_with(|| {
                    weld_count += 1;
                    weld_count - 1
                })
        })
        .collect();
    WeldedVertices {
        weld_of_vertex,
        weld_count,
    }
}

/// The angle between two edges of a triangle; zero when an edge has no length.
fn corner_angle(edge_a: DVec3, edge_b: DVec3) -> f64 {
    let (length_a, length_b) = (edge_a.length(), edge_b.length());
    if !(length_a > 1e-12 && length_b > 1e-12) {
        return 0.0;
    }
    (edge_a.dot(edge_b) / (length_a * length_b))
        .clamp(-1.0, 1.0)
        .acos()
}

/// For each welded vertex, the sum of its triangles' unit normals, weighted by the angle of the triangle there.
fn sum_welded_normals(mesh: &RawMesh, welded: &WeldedVertices) -> Vec<DVec3> {
    let mut sums = vec![DVec3::ZERO; welded.weld_count as usize];
    for corners in mesh.indices.as_chunks::<3>().0 {
        if corners
            .iter()
            .any(|&corner| corner as usize >= mesh.vertices.len())
        {
            continue;
        }
        let positions =
            [0, 1, 2].map(|i| Vec3::from(mesh.vertices[corners[i] as usize].position).as_dvec3());
        let face_cross = (positions[1] - positions[0]).cross(positions[2] - positions[0]);
        let face_length = face_cross.length();
        if !(face_length > 1e-14) {
            continue;
        }
        let face_normal = face_cross / face_length;
        for corner in 0..3 {
            let angle = corner_angle(
                positions[(corner + 1) % 3] - positions[corner],
                positions[(corner + 2) % 3] - positions[corner],
            );
            sums[welded.weld_of_vertex[corners[corner] as usize] as usize] += face_normal * angle;
        }
    }
    sums
}

/// Hard edges, UV seams and split material borders share one averaged normal, so inverted-hull outlines stay closed
/// instead of cracking open.
pub fn compute_smoothed_outline_normals(mesh: &mut RawMesh) {
    let vertex_count = mesh.vertices.len();
    if vertex_count == 0 || mesh.indices.len() < 3 {
        return;
    }
    let welded = weld_by_position(&mesh.vertices);
    let normal_sums = sum_welded_normals(mesh, &welded);
    if mesh.extra_vertices.len() != vertex_count {
        mesh.extra_vertices = vec![ExtraVertex::default(); vertex_count];
    }
    for (index, extra) in mesh.extra_vertices.iter_mut().enumerate() {
        let sum = normal_sums[welded.weld_of_vertex[index] as usize];
        let smoothed = if sum.dot(sum) > 1e-20 {
            sum.normalize().as_vec3()
        } else {
            Vec3::from(mesh.vertices[index].normal)
        };
        extra.outline_normal_octahedral = encode_octahedral_normal(smoothed);
    }
    mesh.vertex_flags |= vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_OUTLINE_NORMAL;
}

/// The streams that the mesh really has.
#[derive(Clone, Copy)]
struct Layout {
    extra: bool,
    skin: bool,
    /// Zero for a mesh without morphs.
    morph_targets: usize,
}

impl Layout {
    fn of(mesh: &RawMesh) -> Self {
        let has = |flag: u32| mesh.vertex_flags & flag != 0;
        let targets = mesh.morph_names.len();
        let has_morph = has(vertex_flag::HAS_MORPH_TARGETS)
            && targets <= MAX_MORPH_TARGETS as usize
            && mesh.morph_deltas.len() == targets * mesh.vertices.len();
        Self {
            extra: has(vertex_flag::HAS_EXTRA_STREAM)
                && mesh.extra_vertices.len() == mesh.vertices.len(),
            skin: has(vertex_flag::HAS_SKINNING) && mesh.skin_vertices.len() == mesh.vertices.len(),
            morph_targets: if has_morph { targets } else { 0 },
        }
    }

    fn vertex_flags(self, mesh: &RawMesh) -> u32 {
        let mut flags = 0;
        if self.extra {
            flags |= mesh.vertex_flags
                & (vertex_flag::HAS_EXTRA_STREAM
                    | vertex_flag::HAS_COLOR0
                    | vertex_flag::HAS_TEXTURE_COORDINATE1
                    | vertex_flag::HAS_OUTLINE_NORMAL);
        }
        if self.skin {
            flags |= vertex_flag::HAS_SKINNING;
        }
        if self.morph_targets > 0 {
            flags |= vertex_flag::HAS_MORPH_TARGETS;
        }
        flags
    }
}

/// One hash per vertex over all its morph deltas, so that vertices that move apart are not merged.
fn hash_morph_deltas(mesh: &RawMesh, target_count: usize) -> Vec<[u64; 2]> {
    let vertex_count = mesh.vertices.len();
    let mut slice = vec![MorphDelta::default(); target_count];
    (0..vertex_count)
        .map(|vertex| {
            for (target, delta) in slice.iter_mut().enumerate() {
                *delta = mesh.morph_deltas[target * vertex_count + vertex];
            }
            let hash = content_hash(bytemuck::cast_slice(&slice));
            [hash.high, hash.low]
        })
        .collect()
}

/// Streams with the same vertex order; the optional ones are empty when the mesh lacks them.
#[derive(Default)]
struct Streams {
    base: Vec<StaticVertex>,
    extra: Vec<ExtraVertex>,
    skin: Vec<SkinnedVertex>,
    /// The input vertex of each vertex, to find its morph deltas. Only for a mesh with morphs.
    original: Vec<u32>,
}

fn remap_stream<T: Copy + Default>(source: &[T], remap: &[u32], new_count: usize) -> Vec<T> {
    const UNUSED: u32 = u32::MAX;
    if source.is_empty() {
        return Vec::new();
    }
    let mut remapped = vec![T::default(); new_count];
    for (value, &to) in source.iter().zip(remap) {
        if to != UNUSED {
            remapped[to as usize] = *value;
        }
    }
    remapped
}

impl Streams {
    fn gather(mesh: &RawMesh, layout: Layout, submesh: Submesh) -> Result<Self> {
        let first = submesh.first_index as usize;
        let sources = &mesh.indices[first..first + submesh.index_count as usize];
        if sources
            .iter()
            .any(|&source| source as usize >= mesh.vertices.len())
        {
            bail!("Mesh index out of vertex bounds");
        }
        let mut streams = Self {
            base: sources.iter().map(|&i| mesh.vertices[i as usize]).collect(),
            ..Self::default()
        };
        if layout.extra {
            streams.extra = sources
                .iter()
                .map(|&i| mesh.extra_vertices[i as usize])
                .collect();
        }
        if layout.skin {
            streams.skin = sources
                .iter()
                .map(|&i| mesh.skin_vertices[i as usize])
                .collect();
        }
        if layout.morph_targets > 0 {
            streams.original = sources.to_vec();
        }
        Ok(streams)
    }

    fn unique_remap(&self, morph_hashes: &[[u64; 2]]) -> (Vec<u32>, usize) {
        let hashes: Vec<[u64; 2]> = self
            .original
            .iter()
            .map(|&source| morph_hashes[source as usize])
            .collect();
        let mut streams = vec![VertexStream::new(self.base.as_ptr())];
        if !self.extra.is_empty() {
            streams.push(VertexStream::new(self.extra.as_ptr()));
        }
        if !self.skin.is_empty() {
            streams.push(VertexStream::new(self.skin.as_ptr()));
        }
        if !hashes.is_empty() {
            streams.push(VertexStream::new(hashes.as_ptr()));
        }
        let (count, remap) = meshopt::generate_vertex_remap_multi(self.base.len(), &streams, None);
        (remap, count)
    }

    fn remapped(&self, remap: &[u32], new_count: usize) -> Self {
        Self {
            base: remap_stream(&self.base, remap, new_count),
            extra: remap_stream(&self.extra, remap, new_count),
            skin: remap_stream(&self.skin, remap, new_count),
            original: remap_stream(&self.original, remap, new_count),
        }
    }

    fn append(&mut self, other: &Self) {
        self.base.extend_from_slice(&other.base);
        self.extra.extend_from_slice(&other.extra);
        self.skin.extend_from_slice(&other.skin);
        self.original.extend_from_slice(&other.original);
    }
}

/// Tangents as glTF 2.0 asks for (MikkTSpace), which is what normal maps are baked with. `corners` holds three vertices
/// per triangle and `sources` the vertex each came from: corners of one vertex keep one tangent unless its triangles
/// mirror the texture or turn it by more than 5 degrees, because every further tangent costs a vertex.
fn generate_tangents(corners: &mut [StaticVertex], sources: &[u32]) {
    let min_shared_cosine = 5f32.to_radians().cos();
    let positions: Vec<_> = corners.iter().map(|corner| corner.position).collect();
    let normals: Vec<_> = corners.iter().map(|corner| corner.normal).collect();
    let uvs: Vec<_> = corners.iter().map(|corner| corner.uv0).collect();
    let options = TangentOptions::Compatible | TangentOptions::ZeroFallback;
    let tangents = meshopt::generate_tangents(None, &positions, &normals, &uvs, options);
    let mut tangents_of_vertex: HashMap<u32, Vec<[f32; 4]>> = HashMap::new();
    for ((corner, source), [x, y, z, w]) in corners.iter_mut().zip(sources).zip(tangents) {
        let mut direction = Vec3::new(x, y, z);
        if direction == Vec3::ZERO {
            let normal = Vec3::from(corner.normal);
            let across = if normal.y.abs() < 0.99 {
                Vec3::UP
            } else {
                Vec3::RIGHT
            };
            direction = safe_normalize(across.cross(normal), Vec3::RIGHT);
        }
        // glTF's V points down the image, a normal map's Y up.
        let sign = -w;
        let kept = tangents_of_vertex.entry(*source).or_default();
        let shared = kept.iter().find(|[x, y, z, w]| {
            *w == sign && Vec3::new(*x, *y, *z).dot(direction) >= min_shared_cosine
        });
        corner.tangent = shared.copied().unwrap_or_else(|| {
            let tangent = [direction.x, direction.y, direction.z, sign];
            kept.push(tangent);
            tangent
        });
    }
}

fn positions_of(vertices: &[StaticVertex]) -> VertexDataAdapter<'_> {
    const POSITION_OFFSET: usize = std::mem::offset_of!(StaticVertex, position);
    VertexDataAdapter::new(
        bytemuck::cast_slice(vertices),
        size_of::<StaticVertex>(),
        POSITION_OFFSET,
    )
    .expect("the bytes are whole vertices")
}

#[derive(Default)]
struct Merged {
    vertices: Streams,
    indices: Vec<u32>,
    submeshes: Vec<SubmeshRecord>,
}

/// One flag per vertex: whether a morph target moves it. A level is simplified at rest, so its error says nothing about
/// a vertex that moves; such a vertex stays in every level.
fn find_morphed_vertices(mesh: &RawMesh, target_count: usize, vertices: &Streams) -> Vec<bool> {
    let mut moved = vec![false; vertices.base.len()];
    for (moved, &original) in moved.iter_mut().zip(&vertices.original) {
        *moved = (0..target_count).any(|target| {
            mesh.morph_deltas[target * mesh.vertices.len() + original as usize].position != [0.0; 3]
        });
    }
    moved
}

fn longest_uv_range(vertices: &[StaticVertex]) -> f32 {
    let mut longest = 0.0;
    for axis in 0..2 {
        let first = vertices[0].uv0[axis];
        let (mut low, mut high) = (first, first);
        for vertex in vertices {
            low = min(low, vertex.uv0[axis]);
            high = max(high, vertex.uv0[axis]);
        }
        longest = max(longest, high - low);
    }
    longest
}

fn append_simplified_lods(
    lod0_indices: &[u32],
    vertices: &[StaticVertex],
    kept: &[bool],
    submesh: &mut SubmeshRecord,
    merged_indices: &mut Vec<u32>,
) {
    const LOD_RATIOS: [f32; MAX_MESH_LODS - 1] = [0.5, 0.25, 0.125];
    const MAX_ERRORS: [f32; MAX_MESH_LODS - 1] = [0.02, 0.05, 0.10];
    // The error also counts normals that turn and texture coordinates that shift. It is relative to the longest side of
    // the mesh, so a shift by the whole range of the coordinates counts as much as one by that side.
    const NORMAL_WEIGHT: f32 = 0.5;
    // A flat color often puts every vertex on one texel. No shift shows there, and a weight would only blow up rounding
    // errors until they stop the simplifier.
    const ONE_TEXEL_UV: f32 = 1.0 / 8192.0;
    let uv_range = longest_uv_range(vertices);
    let uv_weight = if uv_range > ONE_TEXEL_UV {
        1.0 / uv_range
    } else {
        0.0
    };
    let weights = [
        NORMAL_WEIGHT,
        NORMAL_WEIGHT,
        NORMAL_WEIGHT,
        0.0,
        0.0,
        0.0,
        0.0,
        uv_weight,
        uv_weight,
    ];
    // From the first vertex's normal on; the last vertex's attributes end inside it.
    let floats: &[f32] = bytemuck::cast_slice(vertices);
    let attributes = &floats[std::mem::offset_of!(StaticVertex, normal) / size_of::<f32>()..];
    for (ratio, max_error) in LOD_RATIOS.into_iter().zip(MAX_ERRORS) {
        let target = usize::max(12, ((lod0_indices.len() as f32 * ratio) as usize / 3) * 3);
        let mut error = 0.0;
        let mut simplified = meshopt::simplify_with_attributes_and_locks(
            lod0_indices,
            &positions_of(vertices),
            attributes,
            &weights,
            size_of::<StaticVertex>(),
            kept,
            target,
            max_error,
            SimplifyOptions::None,
            Some(&mut error),
        );
        let count = simplified.len();
        if count < 3 || count >= submesh.lods[submesh.lod_count as usize - 1].index_count as usize {
            break;
        }
        meshopt::optimize_vertex_cache_in_place(&mut simplified, vertices.len());
        submesh.lods[submesh.lod_count as usize] = LodSlice {
            first_index: merged_indices.len() as u32,
            index_count: count as u32,
            simplify_error_relative: error,
            ..LodSlice::default()
        };
        submesh.lod_count += 1;
        merged_indices.append(&mut simplified);
    }
}

/// The coarsest level's vertices come first, so a far character is deformed by its first vertices alone.
fn coarsest_first_remap(
    submesh: &SubmeshRecord,
    merged_indices: &[u32],
    vertex_count: usize,
) -> Vec<u32> {
    let mut coarsest_first = Vec::new();
    for lod in submesh.lods[..submesh.lod_count as usize].iter().rev() {
        let first = lod.first_index as usize;
        coarsest_first.extend_from_slice(&merged_indices[first..first + lod.index_count as usize]);
    }
    meshopt::optimize_vertex_fetch_remap(&coarsest_first, vertex_count)
}

fn cook_submesh(
    mesh: &RawMesh,
    layout: Layout,
    submesh: Submesh,
    morph_hashes: &[[u64; 2]],
    merged: &mut Merged,
) -> Result<()> {
    const MIN_INDICES_FOR_LODS: usize = 36;
    const OVERDRAW_THRESHOLD: f32 = 1.05;
    let mut gathered = Streams::gather(mesh, layout, submesh)?;
    if submesh.needs_tangents {
        let first = submesh.first_index as usize;
        let sources = &mesh.indices[first..first + submesh.index_count as usize];
        generate_tangents(&mut gathered.base, sources);
    }
    let (mut lod0_indices, unique_count) = gathered.unique_remap(morph_hashes);
    let unique = gathered.remapped(&lod0_indices, unique_count);
    meshopt::optimize_vertex_cache_in_place(&mut lod0_indices, unique_count);
    meshopt::optimize_overdraw_in_place(
        &mut lod0_indices,
        &positions_of(&unique.base),
        OVERDRAW_THRESHOLD,
    );

    let bounds = bounds_of(&unique.base, lod0_indices.iter().copied());
    let first_index = merged.indices.len();
    let mut record = SubmeshRecord {
        base_vertex: merged.vertices.base.len() as u32,
        vertex_count: unique_count as u32,
        material_slot: submesh.material_slot,
        lod_count: 1,
        bounds_min: bounds.min,
        bounds_max: bounds.max,
        bounding_sphere: bounds.sphere,
        ..SubmeshRecord::default()
    };
    record.lods[0] = LodSlice {
        first_index: first_index as u32,
        index_count: lod0_indices.len() as u32,
        ..LodSlice::default()
    };
    merged.indices.extend_from_slice(&lod0_indices);
    if lod0_indices.len() >= MIN_INDICES_FOR_LODS {
        let kept = find_morphed_vertices(mesh, layout.morph_targets, &unique);
        append_simplified_lods(
            &lod0_indices,
            &unique.base,
            &kept,
            &mut record,
            &mut merged.indices,
        );
    }

    let fetch_remap = coarsest_first_remap(&record, &merged.indices, unique_count);
    for index in &mut merged.indices[first_index..] {
        *index = fetch_remap[*index as usize];
    }
    merged
        .vertices
        .append(&unique.remapped(&fetch_remap, unique_count));
    merged.submeshes.push(record);
    Ok(())
}

#[derive(Default)]
struct CookedMorphs {
    table: Vec<MorphTargetRecord>,
    names: String,
    deltas: Vec<MorphDelta>,
    longest_delta_m: f32,
}

fn gather_morphs(mesh: &RawMesh, target_count: usize, vertices: &Streams) -> CookedMorphs {
    let mut morphs = CookedMorphs::default();
    for (target, name) in mesh.morph_names.iter().enumerate() {
        let weight = mesh
            .default_morph_weights
            .get(target)
            .copied()
            .filter(|weight| weight.is_finite());
        morphs.table.push(MorphTargetRecord {
            name_offset: morphs.names.len() as u32,
            name_length: name.len() as u32,
            default_weight: weight.unwrap_or(0.0),
        });
        morphs.names.push_str(name);
    }
    morphs.deltas.reserve(target_count * vertices.base.len());
    for target in 0..target_count {
        for &original in &vertices.original {
            let delta = mesh.morph_deltas[target * mesh.vertices.len() + original as usize];
            morphs.deltas.push(delta);
            morphs.longest_delta_m =
                max(morphs.longest_delta_m, Vec3::from(delta.position).length());
        }
    }
    morphs
}

/// The mesh and submesh bounds: grown by the largest morph delta, and much looser for skinned meshes, whose limbs move.
fn grow_bounds(
    header: &mut MeshHeader,
    submeshes: &mut [SubmeshRecord],
    has_skin: bool,
    longest_delta_m: f32,
) {
    let loosen = |radius: f32| radius * 1.45 + 0.45;
    header.bounding_sphere[3] += longest_delta_m;
    for submesh in submeshes.iter_mut() {
        submesh.bounding_sphere[3] += longest_delta_m;
    }
    if has_skin {
        header.bounding_sphere[3] = loosen(header.bounding_sphere[3]);
        for submesh in submeshes {
            let radius = max(
                header.bounding_sphere[3],
                loosen(submesh.bounding_sphere[3]),
            );
            submesh.bounding_sphere = header.bounding_sphere;
            submesh.bounding_sphere[3] = radius;
        }
    }
}

pub fn cook_mesh_data(mesh: &RawMesh, source_hash: Uuid) -> Result<Cooked> {
    if mesh.vertices.is_empty() || mesh.indices.is_empty() {
        bail!("Mesh has empty vertices or indices");
    }
    let layout = Layout::of(mesh);
    let has_morph = layout.morph_targets > 0;
    let morph_hashes = if has_morph {
        hash_morph_deltas(mesh, layout.morph_targets)
    } else {
        Vec::new()
    };
    let whole_mesh = [Submesh {
        index_count: mesh.indices.len() as u32,
        ..Submesh::default()
    }];
    let submeshes = if mesh.submeshes.is_empty() {
        &whole_mesh
    } else {
        mesh.submeshes.as_slice()
    };

    let mut merged = Merged::default();
    for &submesh in submeshes {
        let end = submesh.first_index as usize + submesh.index_count as usize;
        if submesh.index_count < 3
            || !submesh.index_count.is_multiple_of(3)
            || end > mesh.indices.len()
        {
            continue;
        }
        cook_submesh(mesh, layout, submesh, &morph_hashes, &mut merged)?;
    }
    if merged.submeshes.is_empty() || merged.vertices.base.is_empty() || merged.indices.is_empty() {
        bail!("No valid submeshes produced during cooking");
    }

    let morphs = if has_morph {
        gather_morphs(mesh, layout.morph_targets, &merged.vertices)
    } else {
        CookedMorphs::default()
    };
    let bounds = bounds_of(&merged.vertices.base, 0..merged.vertices.base.len() as u32);
    let mut header = MeshHeader {
        total_vertex_count: merged.vertices.base.len() as u32,
        total_index_count: merged.indices.len() as u32,
        submesh_count: merged.submeshes.len() as u32,
        vertex_flags: layout.vertex_flags(mesh),
        morph_target_count: layout.morph_targets as u32,
        bounds_min: bounds.min,
        bounds_max: bounds.max,
        bounding_sphere: bounds.sphere,
        ..MeshHeader::default()
    };
    grow_bounds(
        &mut header,
        &mut merged.submeshes,
        layout.skin,
        morphs.longest_delta_m,
    );

    let materials = if mesh.material_paths.is_empty() {
        String::new()
    } else {
        Json::from(mesh.material_paths.clone()).to_compact_text()
    };
    let mut chunks = vec![
        Chunk::new(chunk::MESH_HEADER, bytemuck::bytes_of(&header)),
        Chunk::new(
            chunk::SUBMESH_TABLE,
            bytemuck::cast_slice(&merged.submeshes),
        ),
        Chunk::new(
            chunk::VERTEX_BASE,
            bytemuck::cast_slice(&merged.vertices.base),
        ),
    ];
    if layout.extra {
        chunks.push(Chunk::new(
            chunk::VERTEX_EXTRA,
            bytemuck::cast_slice(&merged.vertices.extra),
        ));
    }
    if layout.skin {
        chunks.push(Chunk::new(
            chunk::VERTEX_SKIN,
            bytemuck::cast_slice(&merged.vertices.skin),
        ));
    }
    if has_morph {
        chunks.push(Chunk::new(
            chunk::MORPH_TARGET_TABLE,
            bytemuck::cast_slice(&morphs.table),
        ));
        if !morphs.names.is_empty() {
            chunks.push(Chunk::new(
                chunk::MORPH_TARGET_NAMES,
                morphs.names.as_bytes(),
            ));
        }
        chunks.push(Chunk::new(
            chunk::VERTEX_MORPH,
            bytemuck::cast_slice(&morphs.deltas),
        ));
    }
    chunks.push(Chunk::new(
        chunk::INDEX_U32,
        bytemuck::cast_slice(&merged.indices),
    ));
    if mesh.emission.area_m2 > 0.0 {
        chunks.push(Chunk::new(
            chunk::MESH_EMISSION,
            bytemuck::bytes_of(&mesh.emission),
        ));
    }
    if !materials.is_empty() {
        chunks.push(Chunk::new(chunk::MATERIAL_REF_TABLE, materials.as_bytes()));
    }
    format::serialize_container(AssetKind::Mesh, source_hash, &chunks).context("mesh container")
}
