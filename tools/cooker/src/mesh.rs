//! Cooks one mesh: merges equal vertices, orders them for the GPU, and makes the simplified levels.

use std::collections::{HashMap, HashSet};

use crate::format::{
    self, AssetKind, Chunk, CollisionHeader, Cooked, ExtraVertex, LodSlice, MAX_MESH_LODS,
    MAX_MORPH_TARGETS, MeshEmission, MeshHeader, MorphDelta, MorphTargetRecord, OctahedralNormal,
    OctahedralTangent, SkinnedVertex, StaticVertex, SubmeshRecord, chunk, content_hash,
    vertex_flag,
};
use bytemuck::{Pod, Zeroable};
use meshoptimizer::{
    SIMPLIFY_ERROR_ABSOLUTE, SIMPLIFY_PERMISSIVE, SIMPLIFY_PRUNE, SIMPLIFY_VERTEX_LOCK, Stream,
};
use plana_asset::mesh::MeshCollision;
use plana_asset::mesh_codec::PackedList;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{DVec3, Vec3, Vec4, safe_normalize};
use plana_core::uuid::Uuid;

/// A `StaticVertex` before it is packed.
#[derive(Clone, Copy, Debug, PartialEq, Pod, Zeroable)]
#[repr(C)]
pub struct RawVertex {
    pub position: [f32; 3],
    pub normal: [f32; 3],
    /// The last is the side of the bitangent, 1 or -1.
    pub tangent: [f32; 4],
    pub uv0: [f32; 2],
}

impl Default for RawVertex {
    fn default() -> Self {
        Self {
            position: [0.0; 3],
            normal: [0.0, 1.0, 0.0],
            tangent: [1.0, 0.0, 0.0, 1.0],
            uv0: [0.0; 2],
        }
    }
}

impl RawVertex {
    fn packed(&self) -> StaticVertex {
        StaticVertex {
            position: self.position,
            normal: OctahedralNormal::new(self.normal.into()),
            tangent: OctahedralTangent::new(self.tangent),
            uv0: self.uv0,
        }
    }
}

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
    pub vertices: Vec<RawVertex>,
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
    /// Only of a model.
    pub collision: Option<MeshCollision>,
    /// It is never seen from much further or closer, so it gets no simplified levels.
    pub is_for_one_distance: bool,
    /// It goes on in other meshes beside it, which may show another level: below the rim of each simplified level hangs
    /// a skirt that hides the gap. Its vertex colors are the shares of ground materials.
    pub is_ground_tile: bool,
}

struct Bounds {
    min: [f32; 3],
    max: [f32; 3],
    sphere: [f32; 4],
}

fn bounds_of(vertices: &[RawVertex], indices: impl Iterator<Item = u32> + Clone) -> Bounds {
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
    let mut max_distance_squared = 1e-6_f32;
    for point in points {
        let from_center = point - center;
        max_distance_squared = max_distance_squared.max(from_center.dot(from_center));
    }
    Bounds {
        min: min_point.to_array(),
        max: max_point.to_array(),
        sphere: [center.x, center.y, center.z, max_distance_squared.sqrt()],
    }
}

struct WeldedVertices {
    weld_of_vertex: Vec<u32>,
    weld_count: u32,
}

/// Vertices in the same hundredth of a millimeter are one.
fn weld_by_position(vertices: &[RawVertex]) -> WeldedVertices {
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
        extra.outline_normal = OctahedralNormal::new(smoothed);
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
    base: Vec<RawVertex>,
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

    fn unique_remap(&self, morph_hashes: &[[u64; 2]]) -> Result<(Vec<u32>, usize)> {
        let hashes: Vec<[u64; 2]> = self
            .original
            .iter()
            .map(|&source| morph_hashes[source as usize])
            .collect();
        let mut streams = vec![stream_of(&self.base)];
        if !self.extra.is_empty() {
            streams.push(stream_of(&self.extra));
        }
        if !self.skin.is_empty() {
            streams.push(stream_of(&self.skin));
        }
        if !hashes.is_empty() {
            streams.push(stream_of(&hashes));
        }
        let vertex_count = self.base.len();
        let mut remap = vec![0; vertex_count];
        let count = meshoptimizer::generate_vertex_remap_multi::<u32>(
            &mut remap,
            None,
            vertex_count,
            vertex_count,
            &streams,
            streams.len(),
        )
        .map_err(not_optimized)?;
        Ok((remap, count))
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
fn generate_tangents(corners: &mut [RawVertex], sources: &[u32]) -> Result<()> {
    let min_shared_cosine = 5f32.to_radians().cos();
    let positions: Vec<_> = corners.iter().map(|corner| corner.position).collect();
    let normals: Vec<_> = corners.iter().map(|corner| corner.normal).collect();
    let uvs: Vec<_> = corners.iter().map(|corner| corner.uv0).collect();
    let mut tangents = vec![[0.0; 4]; corners.len()];
    meshoptimizer::generate_tangents::<u32>(
        tangents.as_flattened_mut(),
        None,
        corners.len(),
        positions.as_flattened(),
        corners.len(),
        size_of::<[f32; 3]>(),
        normals.as_flattened(),
        size_of::<[f32; 3]>(),
        uvs.as_flattened(),
        size_of::<[f32; 2]>(),
        meshoptimizer::TANGENT_COMPATIBLE | meshoptimizer::TANGENT_ZERO_FALLBACK,
    )
    .map_err(not_optimized)?;
    let mut tangents_of_vertex: HashMap<u32, Vec<[f32; 4]>> = HashMap::new();
    for ((corner, source), [x, y, z, w]) in corners.iter_mut().zip(sources).zip(tangents) {
        let mut direction = Vec3::new(x, y, z);
        if direction == Vec3::ZERO {
            let normal = Vec3::from(corner.normal);
            let across = if normal.y.abs() < 0.99 {
                Vec3::Y
            } else {
                Vec3::X
            };
            direction = safe_normalize(across.cross(normal), Vec3::X);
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
    Ok(())
}

fn stream_of<T: Pod>(vertices: &[T]) -> Stream<'_> {
    Stream {
        data: bytemuck::cast_slice(vertices),
        size: size_of::<T>(),
        stride: size_of::<T>(),
    }
}

/// The floats of the vertices, from the first position on.
fn floats_of(vertices: &[RawVertex]) -> &[f32] {
    const _: () = assert!(std::mem::offset_of!(RawVertex, position) == 0);
    bytemuck::cast_slice(vertices)
}

pub(crate) fn not_optimized(error: meshoptimizer::Error) -> Error {
    Error::invalid(format!("meshoptimizer refuses the mesh: {error}"))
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

fn longest_uv_range(vertices: &[RawVertex]) -> f32 {
    let mut longest = 0.0_f32;
    for axis in 0..2 {
        let first = vertices[0].uv0[axis];
        let (mut low, mut high) = (first, first);
        for vertex in vertices {
            low = low.min(vertex.uv0[axis]);
            high = high.max(vertex.uv0[axis]);
        }
        longest = longest.max(high - low);
    }
    longest
}

/// A simplified level, whose error is relative to the longest side of the mesh.
struct Level {
    indices: Vec<u32>,
    error: f32,
}

/// Returns the levels after the finest one.
fn simplify_levels(
    lod0_indices: &[u32],
    streams: &Streams,
    kept: &[bool],
    has_layers: bool,
) -> Result<Vec<Level>> {
    const LOD_RATIOS: [f32; MAX_MESH_LODS - 1] = [0.5, 0.25, 0.125];
    const MAX_ERRORS: [f32; MAX_MESH_LODS - 1] = [0.02, 0.05, 0.10];
    // The error also counts normals that turn and texture coordinates that shift. It is relative to the longest side of
    // the mesh, so a shift by the whole range of the coordinates counts as much as one by that side.
    const NORMAL_WEIGHT: f32 = 0.5;
    // A flat color often puts every vertex on one texel. No shift shows there, and a weight would only blow up rounding
    // errors until they stop the simplifier.
    const ONE_TEXEL_UV: f32 = 1.0 / 8192.0;
    const LAYER_WEIGHT: f32 = 0.05;
    let vertices = &streams.base[..];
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
    let of_ground = [
        NORMAL_WEIGHT,
        NORMAL_WEIGHT,
        NORMAL_WEIGHT,
        LAYER_WEIGHT,
        LAYER_WEIGHT,
        LAYER_WEIGHT,
        LAYER_WEIGHT,
    ];
    // From the first vertex's normal on; the last vertex's attributes end inside it.
    let floats = floats_of(vertices);
    let mut attributes = &floats[std::mem::offset_of!(RawVertex, normal) / size_of::<f32>()..];
    let mut attribute_stride = size_of::<RawVertex>();
    let mut weights = &weights[..];
    let ground_attributes: Vec<f32>;
    if has_layers {
        let of_vertex = streams.base.iter().zip(&streams.extra);
        ground_attributes = of_vertex
            .flat_map(|(vertex, extra)| {
                let layers = extra.color0_rgba8.to_le_bytes();
                let layers = layers.map(|share| f32::from(share) / 255.0);
                vertex.normal.into_iter().chain(layers)
            })
            .collect();
        attributes = &ground_attributes;
        attribute_stride = of_ground.len() * size_of::<f32>();
        weights = &of_ground;
    }
    let mut levels: Vec<Level> = Vec::new();
    let locks: Vec<u8> = kept
        .iter()
        .map(|&kept| u8::from(kept) * SIMPLIFY_VERTEX_LOCK)
        .collect();
    for (ratio, max_error) in LOD_RATIOS.into_iter().zip(MAX_ERRORS) {
        let target = usize::max(12, ((lod0_indices.len() as f32 * ratio) as usize / 3) * 3);
        let mut error = 0.0;
        let mut simplified = vec![0; lod0_indices.len()];
        let count = meshoptimizer::simplify_with_attributes(
            &mut simplified,
            lod0_indices,
            lod0_indices.len(),
            floats,
            vertices.len(),
            size_of::<RawVertex>(),
            attributes,
            attribute_stride,
            weights,
            weights.len(),
            Some(&locks),
            target,
            max_error,
            0,
            Some(&mut error),
        )
        .map_err(not_optimized)?;
        simplified.truncate(count);
        let finer = levels.last().map_or(lod0_indices, |level| &level.indices);
        if count < 3 || count >= finer.len() {
            break;
        }
        meshoptimizer::optimize_vertex_cache_in_place(&mut simplified, count, vertices.len())
            .map_err(not_optimized)?;
        levels.push(Level {
            indices: simplified,
            error,
        });
    }
    Ok(levels)
}

/// The edges that only one triangle has, in the direction in which that runs.
fn find_rim(indices: &[u32], vertices: &[RawVertex]) -> Vec<[u32; 2]> {
    // Vertices of one place that look different are one here.
    let mut place_of = HashMap::new();
    let places: Vec<u32> = (0..)
        .zip(vertices)
        .map(|(index, vertex)| {
            *place_of
                .entry(vertex.position.map(f32::to_bits))
                .or_insert(index)
        })
        .collect();
    let edges = || {
        let triangles = indices.as_chunks::<3>().0.iter();
        triangles.flat_map(|&[a, b, c]| [[a, b], [b, c], [c, a]])
    };
    let in_places = |edge: [u32; 2]| edge.map(|corner| places[corner as usize]);
    let known: HashSet<[u32; 2]> = edges().map(in_places).collect();
    edges()
        .filter(|&edge| {
            let [from, to] = in_places(edge);
            !known.contains(&[to, from])
        })
        .collect()
}

/// Hangs a strip into the ground below the rim of each level, as deep as the levels of two neighbors can lie apart.
fn add_skirts(levels: &mut [Level], streams: &mut Streams, longest_side_m: f32) {
    let largest_error = levels.last().map_or(0.0, |level| level.error);
    let depth_m = 2.0 * largest_error * longest_side_m;
    let mut hanging: HashMap<u32, u32> = HashMap::new();
    for level in levels {
        for [from, to] in find_rim(&level.indices, &streams.base) {
            let [below_from, below_to] = [from, to].map(|corner| {
                *hanging.entry(corner).or_insert_with(|| {
                    let mut vertex = streams.base[corner as usize];
                    let down = Vec3::from(vertex.normal) * -depth_m;
                    vertex.position = (Vec3::from(vertex.position) + down).to_array();
                    streams.base.push(vertex);
                    if let Some(&extra) = streams.extra.get(corner as usize) {
                        streams.extra.push(extra);
                    }
                    streams.base.len() as u32 - 1
                })
            });
            let strip = [from, below_from, below_to, from, below_to, to];
            level.indices.extend(strip);
        }
    }
}

/// As few triangles as leave the surface, its colors and its texture no further than `allowed_m` from where they are.
/// One unit of the texture coordinates covers `uv_size_m`; parts smaller than the error vanish. `colors` is empty or has
/// one for each vertex. What is flat within the error becomes flat, also where its sides have other normals or another
/// texture, like the hole of a window.
pub fn simplify_to_error(
    indices: &[u32],
    vertices: &[RawVertex],
    colors: &[Vec4],
    allowed_m: f32,
    uv_size_m: f32,
) -> Result<Vec<u32>> {
    // A channel of the color that goes from nothing to all counts as much as a surface that is off by all that is
    // allowed.
    let color = allowed_m;
    let weights = [uv_size_m, uv_size_m, color, color, color, color];
    let floats = floats_of(vertices);
    let attributes = vertices.iter().enumerate().flat_map(|(index, vertex)| {
        let [u, v] = vertex.uv0;
        let [r, g, b, a] = colors.get(index).copied().unwrap_or_default().to_array();
        [u, v, r, g, b, a]
    });
    let attributes: Vec<f32> = attributes.collect();
    let mut left = indices.to_vec();
    // A pass stops at edges that only the next one can collapse. Each keeps the error to what the one before left.
    loop {
        let mut simplified = vec![0; left.len()];
        let count = meshoptimizer::simplify_with_attributes(
            &mut simplified,
            &left,
            left.len(),
            floats,
            vertices.len(),
            size_of::<RawVertex>(),
            &attributes,
            size_of_val(&weights),
            &weights,
            weights.len(),
            None,
            0,
            allowed_m,
            SIMPLIFY_ERROR_ABSOLUTE | SIMPLIFY_PRUNE | SIMPLIFY_PERMISSIVE,
            None,
        )
        .map_err(not_optimized)?;
        simplified.truncate(count);
        let is_done = 10 * count >= 9 * left.len();
        left = simplified;
        if is_done {
            break;
        }
    }
    face_like_their_triangles(&mut left, vertices);
    Ok(left)
}

/// Where several vertices are at one place, each triangle takes the one that faces as it does.
fn face_like_their_triangles(indices: &mut [u32], vertices: &[RawVertex]) {
    let key = |index: u32| vertices[index as usize].position.map(f32::to_bits);
    let mut at_place: HashMap<_, Vec<u32>> = HashMap::new();
    for index in 0..vertices.len() as u32 {
        at_place.entry(key(index)).or_default().push(index);
    }
    for corners in indices.as_chunks_mut::<3>().0 {
        let [a, b, c] = corners.map(|index| Vec3::from(vertices[index as usize].position));
        let face = (b - a).cross(c - a).normalize_or_zero();
        let fit = |index: u32| face.dot(vertices[index as usize].normal.into());
        for corner in corners {
            for &other in &at_place[&key(*corner)] {
                if fit(other) > fit(*corner) + 0.01 {
                    *corner = other;
                }
            }
        }
    }
}

/// The rough shape in at most so many triangles, whatever that costs.
pub fn simplify_to_count(
    indices: &[u32],
    vertices: &[RawVertex],
    most_triangles: usize,
) -> Result<Vec<u32>> {
    let mut simplified = vec![0; indices.len()];
    let count = meshoptimizer::simplify_sloppy(
        &mut simplified,
        indices,
        indices.len(),
        floats_of(vertices),
        vertices.len(),
        size_of::<RawVertex>(),
        None,
        (3 * most_triangles).min(indices.len()),
        1.0,
        None,
    )
    .map_err(not_optimized)?;
    simplified.truncate(count);
    Ok(simplified)
}

/// The coarsest level's vertices come first, so a far character is deformed by its first vertices alone.
fn coarsest_first_remap(
    submesh: &SubmeshRecord,
    merged_indices: &[u32],
    vertex_count: usize,
) -> Result<Vec<u32>> {
    let mut coarsest_first = Vec::new();
    for lod in submesh.lods[..submesh.lod_count as usize].iter().rev() {
        let first = lod.first_index as usize;
        coarsest_first.extend_from_slice(&merged_indices[first..first + lod.index_count as usize]);
    }
    let mut remap = vec![0; vertex_count];
    let index_count = coarsest_first.len();
    meshoptimizer::optimize_vertex_fetch_remap(
        &mut remap,
        &coarsest_first,
        index_count,
        vertex_count,
    )
    .map_err(not_optimized)?;
    Ok(remap)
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
        generate_tangents(&mut gathered.base, sources)?;
    }
    let (mut lod0_indices, unique_count) = gathered.unique_remap(morph_hashes)?;
    let mut unique = gathered.remapped(&lod0_indices, unique_count);
    let index_count = lod0_indices.len();
    meshoptimizer::optimize_vertex_cache_in_place(&mut lod0_indices, index_count, unique_count)
        .map_err(not_optimized)?;
    meshoptimizer::optimize_overdraw_in_place(
        &mut lod0_indices,
        index_count,
        floats_of(&unique.base),
        unique_count,
        size_of::<RawVertex>(),
        OVERDRAW_THRESHOLD,
    )
    .map_err(not_optimized)?;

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
    if lod0_indices.len() >= MIN_INDICES_FOR_LODS && !mesh.is_for_one_distance {
        let kept = find_morphed_vertices(mesh, layout.morph_targets, &unique);
        let mut levels = simplify_levels(&lod0_indices, &unique, &kept, mesh.is_ground_tile)?;
        if mesh.is_ground_tile {
            let sides = Vec3::from(bounds.max) - Vec3::from(bounds.min);
            add_skirts(&mut levels, &mut unique, sides.max_element());
        }
        for level in levels {
            record.lods[record.lod_count as usize] = LodSlice {
                first_index: merged.indices.len() as u32,
                index_count: level.indices.len() as u32,
                simplify_error_relative: level.error,
                ..LodSlice::default()
            };
            record.lod_count += 1;
            merged.indices.extend(level.indices);
        }
    }
    let unique_count = unique.base.len();
    record.vertex_count = unique_count as u32;

    let fetch_remap = coarsest_first_remap(&record, &merged.indices, unique_count)?;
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
            morphs.longest_delta_m = morphs
                .longest_delta_m
                .max(Vec3::from(delta.position).length());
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
            let radius = header.bounding_sphere[3].max(loosen(submesh.bounding_sphere[3]));
            submesh.bounding_sphere = header.bounding_sphere;
            submesh.bounding_sphere[3] = radius;
        }
    }
}

#[expect(clippy::too_many_lines)]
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
    let vertices: Vec<StaticVertex> = merged.vertices.base.iter().map(RawVertex::packed).collect();
    let packed_vertices = PackedList::of_vertices(&vertices)?;
    let packed_extra = layout
        .extra
        .then(|| PackedList::of_vertices(&merged.vertices.extra));
    let packed_extra = packed_extra.transpose()?;
    let packed_skin = layout
        .skin
        .then(|| PackedList::of_vertices(&merged.vertices.skin));
    let packed_skin = packed_skin.transpose()?;
    let packed_deltas = has_morph.then(|| PackedList::of_vertices(&morphs.deltas));
    let packed_deltas = packed_deltas.transpose()?;
    let packed_indices = PackedList::of_triangles(&merged.indices)?;
    let mut chunks = vec![
        Chunk::new(chunk::MESH_HEADER, bytemuck::bytes_of(&header)),
        Chunk::new(
            chunk::SUBMESH_TABLE,
            bytemuck::cast_slice(&merged.submeshes),
        ),
        packed_vertices.chunk(chunk::VERTEX_BASE),
    ];
    if let Some(packed_extra) = &packed_extra {
        chunks.push(packed_extra.chunk(chunk::VERTEX_EXTRA));
    }
    if let Some(packed_skin) = &packed_skin {
        chunks.push(packed_skin.chunk(chunk::VERTEX_SKIN));
    }
    if let Some(packed_deltas) = &packed_deltas {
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
        chunks.push(packed_deltas.chunk(chunk::VERTEX_MORPH));
    }
    chunks.push(packed_indices.chunk(chunk::INDICES));
    if mesh.emission.area_m2 > 0.0 {
        chunks.push(Chunk::new(
            chunk::MESH_EMISSION,
            bytemuck::bytes_of(&mesh.emission),
        ));
    }
    let (header, counts, corners);
    if let Some(collision) = &mesh.collision {
        let hulls = collision.hulls.iter();
        counts = hulls
            .clone()
            .map(|hull| hull.len() as u32)
            .collect::<Vec<_>>();
        corners = hulls.flatten().map(Vec3::to_array).collect::<Vec<_>>();
        header = CollisionHeader {
            hull_count: counts.len() as u32,
            corner_count: corners.len() as u32,
            needs_triangles: collision.needs_triangles.into(),
        };
        let of = |id, bytes| Chunk::new(id, bytes);
        chunks.extend([
            of(chunk::COLLISION_HEADER, bytemuck::bytes_of(&header)),
            of(chunk::COLLISION_HULLS, bytemuck::cast_slice(&counts)),
            of(chunk::COLLISION_CORNERS, bytemuck::cast_slice(&corners)),
        ]);
    }
    if !materials.is_empty() {
        chunks.push(Chunk::new(chunk::MATERIAL_REF_TABLE, materials.as_bytes()));
    }
    format::serialize_container(AssetKind::Mesh, source_hash, &chunks).context("mesh container")
}
