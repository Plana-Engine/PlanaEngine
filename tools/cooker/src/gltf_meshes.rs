//! The meshes of a model: reads their primitives into the engine's vertices.

use crate::axes;
use crate::body_shapes::append_body_points;
use crate::face_landmarks::{
    FaceLandmarks, FacePoint, count_moved_points, find_face_by_expressions, find_face_by_eyes,
    find_visible_eyes,
};
use crate::files::cooked_mesh_keys;
use crate::format::{
    AlphaMode, AssetKind, ExtraVertex, MAX_MORPH_TARGETS, MeshEmission, MorphDelta, PartRole,
    SkinnedVertex, vertex_flag,
};
use crate::gltf::{Accessor, Attributes, Gltf, Mesh, Number, Primitive};
use crate::gltf_cook::{GltfCookJob, SkinBinding};
use crate::mesh::{RawMesh, RawVertex, Submesh, compute_smoothed_outline_normals, cook_mesh_data};
use crate::srgb;
use crate::texel_positions::UvVertex;
use crate::texture::{DecodedImage, Pixels};
use crate::vrm::{VrmMetadata, find_bound_mesh};
use plana_asset::humanoid::ExpressionPreset;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Mat3, Mat4, Vec2, Vec3, safe_normalize};
use plana_core::uuid::Uuid;
use rayon::prelude::*;
use std::collections::{BTreeMap, BTreeSet};

const LUMINANCE_WEIGHTS: Vec3 = Vec3::new(0.2126, 0.7152, 0.0722);

/// The emission of a mesh added up over its area, triangle by triangle.
#[derive(Clone, Copy, Default)]
struct EmissionSum {
    nits_m2: Vec3,
    squared_luminance_m2: f32,
}

/// The 8-bit texels of an image; none for an HDR one.
fn texels_of(image: &DecodedImage) -> Option<&[u8]> {
    match &image.pixels {
        Pixels::Rgba8(texels) => Some(texels),
        Pixels::Rgba32F(_) => None,
    }
}

fn texel_at(image: &DecodedImage, texels: &[u8], uv: Vec2) -> [u8; 4] {
    let wrap = |coordinate: f32, size: u32| {
        let fraction = coordinate - coordinate.floor();
        ((fraction * size as f32) as u32).min(size - 1)
    };
    let texel = (wrap(uv.y, image.height) as usize * image.width as usize
        + wrap(uv.x, image.width) as usize)
        * 4;
    [
        texels[texel],
        texels[texel + 1],
        texels[texel + 2],
        texels[texel + 3],
    ]
}

/// Visits about every texel of the triangle with these UVs. Returns the share of the triangle that one visit stands for.
fn visit_texels(
    image: &DecodedImage,
    texels: &[u8],
    corners: [Vec2; 3],
    mut on_texel: impl FnMut([u8; 4]),
) -> f32 {
    const MAX_STEPS: f32 = 512.0;
    const THIRD: f32 = 1.0 / 3.0;
    let [a, b, c] = corners;
    let size = Vec2::new(image.width as f32, image.height as f32);
    let longest_edge = ((b - a) * size)
        .length()
        .max(((c - a) * size).length())
        .max(1.0);
    let steps = longest_edge.min(MAX_STEPS).ceil() as u32;
    for row in 0..steps {
        for column in 0..steps - row {
            let weight_b = (row as f32 + THIRD) / steps as f32;
            let weight_c = (column as f32 + THIRD) / steps as f32;
            on_texel(texel_at(
                image,
                texels,
                a + (b - a) * weight_b + (c - a) * weight_c,
            ));
        }
    }
    2.0 / (steps * (steps + 1)) as f32
}

/// The emission of a triangle of 1 square meter with this sRGB texture.
fn sample_triangle(
    image: &DecodedImage,
    texels: &[u8],
    nits: Vec3,
    corners: [Vec2; 3],
) -> EmissionSum {
    let mut sum = EmissionSum::default();
    let share = visit_texels(image, texels, corners, |texel| {
        let linear = Vec3::new(
            srgb::byte_to_linear(texel[0]),
            srgb::byte_to_linear(texel[1]),
            srgb::byte_to_linear(texel[2]),
        );
        let sample = nits * linear;
        let luminance = sample.dot(LUMINANCE_WEIGHTS);
        sum.nits_m2 += sample;
        sum.squared_luminance_m2 += luminance * luminance;
    });
    EmissionSum {
        nits_m2: sum.nits_m2 * share,
        squared_luminance_m2: sum.squared_luminance_m2 * share,
    }
}

fn pack_rgba8(color: [f32; 4]) -> u32 {
    let bytes = color.map(|channel| (channel.clamp(0.0, 1.0) * 255.0).round() as u8);
    u32::from_le_bytes(bytes)
}

fn pack_skin_weights(joints: [u32; 4], raw_weights: [f32; 4]) -> SkinnedVertex {
    const FULL: i32 = 65535;
    let clean = raw_weights.map(|weight| {
        if weight.is_finite() {
            f64::from(weight).max(0.0)
        } else {
            0.0
        }
    });
    let sum = clean[0] + clean[1] + clean[2] + clean[3];
    if !sum.is_finite() || sum <= 1e-6 {
        return SkinnedVertex {
            joints: [0; 4],
            weights: [FULL as u16, 0, 0, 0],
        };
    }
    let mut weights = clean.map(|weight| {
        (weight / sum * f64::from(FULL))
            .round()
            .clamp(0.0, f64::from(FULL)) as u16
    });
    let mut heaviest = 0;
    for index in 1..4 {
        if clean[index] > clean[heaviest] {
            heaviest = index;
        }
    }
    let missing = FULL - weights.iter().map(|&weight| i32::from(weight)).sum::<i32>();
    weights[heaviest] = (i32::from(weights[heaviest]) + missing).clamp(0, FULL) as u16;
    let mut packed = SkinnedVertex {
        joints: joints.map(|joint| joint.min(65535) as u16),
        weights,
    };
    for index in 0..4 {
        if packed.weights[index] == 0 {
            packed.joints[index] = 0;
        }
    }
    packed
}

/// The corners of each triangle whose three indices name a vertex.
fn triangles(indices: &[u32], vertex_count: usize) -> impl Iterator<Item = [usize; 3]> + '_ {
    indices
        .as_chunks::<3>()
        .0
        .iter()
        .map(|corners| {
            [
                corners[0] as usize,
                corners[1] as usize,
                corners[2] as usize,
            ]
        })
        .filter(move |corners| corners.iter().all(|&corner| corner < vertex_count))
}

/// Each vertex gets the sum of its triangles' normals, so larger triangles count more.
fn generate_normals(vertices: &mut [RawVertex], indices: &[u32]) {
    let mut sums = vec![Vec3::ZERO; vertices.len()];
    for corners in triangles(indices, vertices.len()) {
        let [origin, second, third] = corners.map(|corner| Vec3::from(vertices[corner].position));
        let face_normal = (second - origin).cross(third - origin);
        for corner in corners {
            sums[corner] += face_normal;
        }
    }
    for (vertex, sum) in vertices.iter_mut().zip(sums) {
        vertex.normal = safe_normalize(sum, Vec3::Y).to_array();
    }
}

/// Returns false, without a visit, when no attribute of that name holds one value per vertex.
fn visit_attribute<N: Number, const COUNT: usize>(
    gltf: &Gltf,
    attributes: &Attributes,
    name: &str,
    vertex_count: usize,
    visit: impl FnMut(usize, [N; COUNT]),
) -> bool {
    let accessor = attributes
        .accessor(name)
        .and_then(|index| gltf.accessors.get(index));
    let is_usable =
        |accessor: &&Accessor| accessor.count == vertex_count && Gltf::is_shaped::<COUNT>(accessor);
    let Some(accessor) = accessor.filter(is_usable) else {
        return false;
    };
    gltf.visit(accessor, visit);
    true
}

/// The vertices, and whether the file has their tangents.
fn read_vertices(
    gltf: &Gltf,
    primitive: &Primitive,
    vertex_count: usize,
    indices: &[u32],
) -> (Vec<RawVertex>, bool) {
    let mut vertices = vec![RawVertex::default(); vertex_count];
    let attributes = &primitive.attributes;
    visit_attribute(gltf, attributes, "POSITION", vertex_count, |i, value| {
        vertices[i].position = value;
    });
    let has_normals = visit_attribute(gltf, attributes, "NORMAL", vertex_count, |i, value| {
        vertices[i].normal = value;
    });
    let has_tangents = visit_attribute(gltf, attributes, "TANGENT", vertex_count, |i, value| {
        vertices[i].tangent = value;
    });
    visit_attribute(gltf, attributes, "TEXCOORD_0", vertex_count, |i, value| {
        vertices[i].uv0 = value;
    });
    if !has_normals {
        generate_normals(&mut vertices, indices);
    }
    (vertices, has_tangents)
}

fn read_extra_vertices(
    gltf: &Gltf,
    primitive: &Primitive,
    vertex_count: usize,
    has_colors: bool,
) -> Vec<ExtraVertex> {
    let mut vertices = vec![ExtraVertex::default(); vertex_count];
    let attributes = &primitive.attributes;
    if has_colors {
        visit_attribute(gltf, attributes, "COLOR_0", vertex_count, |i, rgba| {
            vertices[i].color0_rgba8 = pack_rgba8(rgba);
        });
        visit_attribute(gltf, attributes, "COLOR_0", vertex_count, |i, [r, g, b]| {
            vertices[i].color0_rgba8 = pack_rgba8([r, g, b, 1.0]);
        });
    }
    visit_attribute(gltf, attributes, "TEXCOORD_1", vertex_count, |i, value| {
        vertices[i].uv1 = value;
    });
    vertices
}

/// Stores where each vertex lies on its iris: (0, 0) is the middle, 1 the rim, +X the character's right and +Y up.
fn measure_irises(vertices: &[RawVertex], indices: &[u32], out: &mut [ExtraVertex]) {
    let on_front = |index: u32| {
        let [x, y, _] = vertices[index as usize].position;
        Vec2::new(x, y)
    };
    for is_right in [false, true] {
        let here = || {
            let indices = indices.iter().copied();
            indices.filter(|&index| (on_front(index).x > 0.0) == is_right)
        };
        let low = here().map(on_front).fold(Vec2::splat(f32::MAX), Vec2::min);
        let high = here().map(on_front).fold(Vec2::splat(f32::MIN), Vec2::max);
        let half_size = ((high - low) * 0.5).max(Vec2::splat(1e-6));
        for index in here() {
            let from_middle = on_front(index) - (low + high) * 0.5;
            out[index as usize].uv1 = [from_middle.x / half_size.x, from_middle.y / half_size.y];
        }
    }
}

fn read_skin_vertices(
    gltf: &Gltf,
    primitive: &Primitive,
    vertex_count: usize,
    skin: Option<&SkinBinding>,
) -> Vec<SkinnedVertex> {
    let mut joints = vec![[0u32; 4]; vertex_count];
    let mut weights = vec![[0f32; 4]; vertex_count];
    let attributes = &primitive.attributes;
    let has_skin =
        visit_attribute(gltf, attributes, "JOINTS_0", vertex_count, |i, value| {
            joints[i] = value;
        }) && visit_attribute(gltf, attributes, "WEIGHTS_0", vertex_count, |i, value| {
            weights[i] = value;
        });
    if !has_skin {
        return vec![SkinnedVertex::default(); vertex_count];
    }
    let to_skeleton = |joint: u32| match skin {
        Some(skin) => skin
            .skeleton_joints
            .get(joint as usize)
            .copied()
            .map_or(0, u32::from),
        None => joint,
    };
    joints
        .iter()
        .zip(weights)
        .map(|(joints, weights)| pack_skin_weights(joints.map(to_skeleton), weights))
        .collect()
}

struct PrimitiveMorph {
    vertex_count: usize,
    target_major_deltas: Vec<MorphDelta>,
}

fn read_morph(
    gltf: &Gltf,
    primitive: &Primitive,
    vertex_count: usize,
    target_count: usize,
    turned_to_engine_forward: bool,
) -> PrimitiveMorph {
    let mut deltas = vec![MorphDelta::default(); target_count * vertex_count];
    let to_engine = |value: [f32; 3]| {
        let value = Vec3::from(value);
        if !value.is_finite() {
            return [0.0; 3];
        }
        let engine = if turned_to_engine_forward {
            axes::turn_to_engine_forward(value)
        } else {
            value
        };
        engine.to_array().map(axes::canonical_zero)
    };
    for (target, attributes) in primitive.targets.iter().take(target_count).enumerate() {
        let deltas = &mut deltas[target * vertex_count..(target + 1) * vertex_count];
        visit_attribute(gltf, attributes, "POSITION", vertex_count, |i, value| {
            deltas[i].position = to_engine(value);
        });
        visit_attribute(gltf, attributes, "NORMAL", vertex_count, |i, value| {
            deltas[i].normal = to_engine(value);
        });
    }
    PrimitiveMorph {
        vertex_count,
        target_major_deltas: deltas,
    }
}

fn pack_morph_deltas(morphs: &[PrimitiveMorph], target_count: usize) -> Vec<MorphDelta> {
    let mut deltas = Vec::new();
    for target in 0..target_count {
        for morph in morphs {
            let first = target * morph.vertex_count;
            deltas.extend_from_slice(&morph.target_major_deltas[first..first + morph.vertex_count]);
        }
    }
    deltas
}

/// Moves a skin's vertices and morph deltas to model space, with the same matrix rules as DeformMesh.slang so that the
/// skinned result stays the same.
fn move_to_model_space(
    joint_to_model: &[Mat4],
    skin_vertices: &[SkinnedVertex],
    vertices: &mut [RawVertex],
    target_major_deltas: &mut [MorphDelta],
) {
    let vertex_count = vertices.len();
    for (index, vertex) in vertices.iter_mut().enumerate() {
        let mut to_model = Mat4::ZERO;
        for influence in 0..4 {
            let weight = f32::from(skin_vertices[index].weights[influence]) / 65535.0;
            to_model += joint_to_model[skin_vertices[index].joints[influence] as usize] * weight;
        }
        let linear = Mat3::from_mat4(to_model);
        let (x, y, z) = (linear.x_axis, linear.y_axis, linear.z_axis);
        let cofactors = Mat3::from_cols(y.cross(z), z.cross(x), x.cross(y));
        let determinant = x.dot(cofactors.x_axis);
        if !determinant.is_normal() {
            continue;
        }
        // Without the scale, so that a morph's normal delta still fits its unit normal.
        let shrink = (determinant * determinant).cbrt();
        let normal_to_model = cofactors / shrink;
        let [x, y, z, w] = vertex.tangent;
        let tangent = safe_normalize(linear * Vec3::new(x, y, z), Vec3::X);
        vertex.position = (to_model * Vec3::from(vertex.position).extend(1.0))
            .truncate()
            .to_array();
        vertex.normal =
            safe_normalize(normal_to_model * Vec3::from(vertex.normal), Vec3::Y).to_array();
        vertex.tangent = [
            tangent.x,
            tangent.y,
            tangent.z,
            if determinant < 0.0 { -w } else { w },
        ];
        for delta in target_major_deltas
            .iter_mut()
            .skip(index)
            .step_by(vertex_count)
        {
            delta.position = (linear * Vec3::from(delta.position)).to_array();
            delta.normal = (normal_to_model * Vec3::from(delta.normal)).to_array();
        }
    }
}

/// `MToon` ignores vertex colors, and models carry black ones.
fn has_colors(vrm: &VrmMetadata, primitive: &Primitive) -> bool {
    let hint = primitive
        .material
        .and_then(|index| vrm.material_hints.get(index));
    primitive.attributes.has("COLOR_0") && !hint.is_some_and(|hint| hint.is_mtoon)
}

fn find_vertex_flags(mesh: &Mesh, vrm: &VrmMetadata) -> u32 {
    let mut flags = 0;
    for primitive in mesh
        .primitives
        .iter()
        .filter(|primitive| primitive.is_triangles)
    {
        let has = |name| primitive.attributes.has(name);
        if has_colors(vrm, primitive) {
            flags |= vertex_flag::HAS_COLOR0 | vertex_flag::HAS_EXTRA_STREAM;
        }
        if has("TEXCOORD_1") {
            flags |= vertex_flag::HAS_TEXTURE_COORDINATE1 | vertex_flag::HAS_EXTRA_STREAM;
        }
        if has("JOINTS_0") && has("WEIGHTS_0") {
            flags |= vertex_flag::HAS_SKINNING;
        }
        if !primitive.targets.is_empty() {
            flags |= vertex_flag::HAS_MORPH_TARGETS;
        }
    }
    flags
}

fn count_morph_targets(mesh: &Mesh) -> usize {
    let triangles = mesh
        .primitives
        .iter()
        .filter(|primitive| primitive.is_triangles);
    triangles
        .map(|primitive| primitive.targets.len())
        .max()
        .unwrap_or(0)
        .min(MAX_MORPH_TARGETS as usize)
}

/// The accessors of a primitive's positions and indices; none for one that is not a triangle list.
fn find_triangle_accessors<'a>(
    gltf: &'a Gltf,
    primitive: &Primitive,
) -> Option<(&'a Accessor, &'a Accessor)> {
    let positions = gltf
        .accessors
        .get(primitive.attributes.accessor("POSITION")?)?;
    let indices = gltf.accessors.get(primitive.indices?)?;
    let is_usable = primitive.is_triangles
        && positions.count > 0
        && Gltf::is_shaped::<3>(positions)
        && indices.count >= 3
        && indices.count.is_multiple_of(3)
        && Gltf::is_shaped::<1>(indices);
    is_usable.then_some((positions, indices))
}

fn read_indices(gltf: &Gltf, accessor: &Accessor) -> Vec<u32> {
    let mut indices = vec![0; accessor.count];
    gltf.visit(accessor, |index, [value]| indices[index] = value);
    indices
}

/// The material that is the skin of the face.
pub struct Face {
    pub material: usize,
    pub landmarks: FaceLandmarks,
}

struct MeshCookWork {
    mesh: RawMesh,
    morph_target_count: usize,
    primitive_morphs: Vec<PrimitiveMorph>,
    /// None for a mesh that a node's own transform draws.
    skin: Option<usize>,
    emission: EmissionSum,
    uses_toon_material: bool,
}

impl GltfCookJob<'_> {
    /// Cooked before the avatar, which is measured from the meshes.
    pub fn cook_meshes(&mut self) -> Result<()> {
        let count = self.gltf.meshes.len();
        self.meshes.resize_with(count, Default::default);
        let names = self.gltf.meshes.iter().map(|mesh| mesh.name.as_str());
        for (index, key) in cooked_mesh_keys(&self.prefix, names)
            .into_iter()
            .enumerate()
        {
            let mesh = self.read_mesh(index)?;
            if mesh.vertices.is_empty() || mesh.indices.is_empty() {
                continue;
            }
            self.meshes[index].logical_path = Some(key.clone());
            let cooked = cook_mesh_data(&mesh, Uuid::from_name(&key))?;
            if !self.garments.is_empty() {
                let mesh = plana_asset::mesh::Mesh::read(&key, &cooked.bytes)?;
                for (material, garment) in &mut self.garments {
                    garment.append(&mesh, material);
                }
            }
            self.save(&key, AssetKind::Mesh, &cooked)?;
            self.summary.meshes += 1;
        }
        Ok(())
    }

    fn name_morph_targets(&self, index: usize, target_count: usize, mesh: &mut RawMesh) {
        if let Some(names) = self.vrm.mesh_morph_names.get(index) {
            mesh.morph_names.clone_from(names);
            mesh.default_morph_weights
                .clone_from(&self.vrm.mesh_default_morph_weights[index]);
        }
        mesh.morph_names.resize(target_count, String::new());
        mesh.default_morph_weights.resize(target_count, 0.0);
        for (target, name) in mesh
            .morph_names
            .iter_mut()
            .enumerate()
            .filter(|(_, name)| name.is_empty())
        {
            *name = format!("morph_{target}");
        }
    }

    /// A mesh without triangles gets no logical path.
    fn read_mesh(&mut self, index: usize) -> Result<RawMesh> {
        let source = &self.gltf.meshes[index];
        let mut vertex_flags = find_vertex_flags(source, &self.vrm);
        if source
            .primitives
            .iter()
            .any(|primitive| self.is_iris(primitive))
        {
            vertex_flags |= vertex_flag::HAS_TEXTURE_COORDINATE1 | vertex_flag::HAS_EXTRA_STREAM;
        }
        let mut work = MeshCookWork {
            mesh: RawMesh {
                vertex_flags,
                ..RawMesh::default()
            },
            morph_target_count: count_morph_targets(source),
            primitive_morphs: Vec::new(),
            skin: self.mesh_to_skin[index],
            emission: EmissionSum::default(),
            uses_toon_material: false,
        };
        self.name_morph_targets(index, work.morph_target_count, &mut work.mesh);
        self.meshes[index]
            .morph_names
            .clone_from(&work.mesh.morph_names);
        for primitive in &source.primitives {
            self.append_primitive(primitive, &mut work)?;
        }
        let mut mesh = work.mesh;
        if mesh.vertices.is_empty() || mesh.indices.is_empty() {
            return Ok(mesh);
        }
        let emission = work.emission;
        if emission.squared_luminance_m2 > 0.0 {
            let luminance_m2 = emission.nits_m2.dot(LUMINANCE_WEIGHTS);
            mesh.emission = MeshEmission {
                nits_m2: emission.nits_m2.to_array(),
                area_m2: luminance_m2 * luminance_m2 / emission.squared_luminance_m2,
            };
        }
        if work.uses_toon_material || self.sidecar.outline_normals {
            compute_smoothed_outline_normals(&mut mesh);
        }
        mesh.morph_deltas = pack_morph_deltas(&work.primitive_morphs, work.morph_target_count);

        Ok(mesh)
    }

    /// All triangles with the material, in the space of their meshes.
    pub fn read_uv_triangles(&self, material: usize) -> Vec<[UvVertex; 3]> {
        let gltf = self.gltf;
        let mut found = Vec::new();
        let primitives = gltf.meshes.iter().flat_map(|mesh| &mesh.primitives);
        for primitive in primitives.filter(|primitive| primitive.material == Some(material)) {
            let Some((positions, indices)) = find_triangle_accessors(gltf, primitive) else {
                continue;
            };
            let count = positions.count;
            let mut vertices = vec![UvVertex::default(); count];
            let attributes = &primitive.attributes;
            visit_attribute(gltf, attributes, "POSITION", count, |i, value| {
                vertices[i].position_m = self.to_engine_forward(value);
            });
            visit_attribute(gltf, attributes, "TEXCOORD_0", count, |i, value| {
                vertices[i].uv = value.into();
            });
            let indices = read_indices(gltf, indices);
            found.extend(
                triangles(&indices, count).map(|corners| corners.map(|corner| vertices[corner])),
            );
        }
        found
    }

    /// How far an expression moves each vertex of a mesh's primitive.
    fn read_expression(
        &self,
        preset: ExpressionPreset,
        mesh: usize,
        primitive: &Primitive,
        vertex_count: usize,
    ) -> Vec<Vec3> {
        let mut offsets_m = vec![Vec3::ZERO; vertex_count];
        let expressions = self.vrm.expressions.iter();
        let binds = expressions
            .filter(|expression| expression.preset == Some(preset))
            .flat_map(|expression| &expression.morph_binds)
            .filter(|bind| find_bound_mesh(bind, &self.node_to_mesh) == Some(mesh));
        for bind in binds {
            let Some(target) = primitive.targets.get(bind.morph_target) else {
                continue;
            };
            visit_attribute(self.gltf, target, "POSITION", vertex_count, |i, value| {
                offsets_m[i] += self.to_engine_forward(value) * bind.weight_scale;
            });
        }
        offsets_m
    }

    fn to_engine_forward(&self, value: [f32; 3]) -> Vec3 {
        if self.turned_to_engine_forward {
            axes::turn_to_engine_forward(value.into())
        } else {
            value.into()
        }
    }

    fn append_face_points(&self, mesh: usize, primitive: &Primitive, out: &mut Vec<FacePoint>) {
        let Some((positions, indices)) = find_triangle_accessors(self.gltf, primitive) else {
            return;
        };
        let count = positions.count;
        let blink_m = self.read_expression(ExpressionPreset::Blink, mesh, primitive, count);
        let mouth_open_m = self.read_expression(ExpressionPreset::Aa, mesh, primitive, count);
        let mut points: Vec<FacePoint> = blink_m
            .into_iter()
            .zip(mouth_open_m)
            .map(|(blink_m, mouth_open_m)| FacePoint {
                blink_m,
                mouth_open_m,
                ..FacePoint::default()
            })
            .collect();
        let attributes = &primitive.attributes;
        visit_attribute(self.gltf, attributes, "POSITION", count, |i, value| {
            points[i].position_m = self.to_engine_forward(value);
        });
        visit_attribute(self.gltf, attributes, "NORMAL", count, |i, value| {
            points[i].normal = self.to_engine_forward(value);
        });
        // The primitives of a mesh may share the vertices of all of them.
        let used: BTreeSet<u32> = read_indices(self.gltf, indices).into_iter().collect();
        out.extend(
            used.into_iter()
                .filter_map(|index| points.get(index as usize)),
        );
    }

    /// None when neither expressions nor eyes show it.
    pub fn find_face(&self) -> Result<Option<Face>> {
        let mut points_of_material: BTreeMap<usize, Vec<FacePoint>> = BTreeMap::new();
        for (index, mesh) in self.gltf.meshes.iter().enumerate() {
            for primitive in &mesh.primitives {
                let material = primitive.material;
                if let Some(material) = material.filter(|&index| index < self.gltf.materials.len())
                {
                    let points = points_of_material.entry(material).or_default();
                    self.append_face_points(index, primitive, points);
                }
            }
        }
        let most_moved = points_of_material
            .iter()
            .max_by_key(|(_, points)| count_moved_points(points));
        if let Some((&material, points)) = most_moved
            && let Some(landmarks) = find_face_by_expressions(points)
        {
            return Ok(Some(Face {
                material,
                landmarks,
            }));
        }

        let mut eyes = Vec::new();
        let mut skins = Vec::new();
        for &material in points_of_material.keys() {
            let role = self.read_part_role(material)?;
            let is_see_through = self.gltf.materials[material].alpha_mode == AlphaMode::Blend;
            if matches!(role, PartRole::Hair | PartRole::Brow)
                || (is_see_through && role != PartRole::Eye)
            {
                continue;
            }
            let triangles = self.read_uv_triangles(material).into_iter();
            let triangles = triangles.map(|corners| corners.map(|corner| corner.position_m));
            if role == PartRole::Eye {
                eyes.extend(triangles);
            } else {
                skins.push((material, triangles.collect()));
            }
        }
        Ok(
            find_visible_eyes(&eyes, &skins).and_then(|(eyes, material)| {
                let landmarks = find_face_by_eyes(&points_of_material[&material], &eyes)?;
                Some(Face {
                    material,
                    landmarks,
                })
            }),
        )
    }

    fn is_iris(&self, primitive: &Primitive) -> bool {
        let material = primitive
            .material
            .and_then(|index| self.materials.get(index));
        material.is_some_and(|material| material.is_iris)
    }

    fn add_material_slot(&mut self, primitive: &Primitive, work: &mut MeshCookWork) -> Result<u32> {
        let path = if let Some(index) = primitive.material {
            let material_count = self.gltf.materials.len();
            if index >= material_count {
                bail!("a mesh names material {index}, but the file has {material_count}");
            }
            let material = &self.materials[index];
            work.uses_toon_material |= material.is_toon;
            material.key.clone()
        } else {
            self.ensure_default_material()?
        };
        let slots = &mut work.mesh.material_paths;
        let slot = slots
            .iter()
            .position(|slot| *slot == path)
            .unwrap_or(slots.len());
        if slot == slots.len() {
            slots.push(path);
        }
        Ok(slot as u32)
    }

    fn add_emission(
        &self,
        primitive: &Primitive,
        vertices: &[RawVertex],
        indices: &[u32],
        sum: &mut EmissionSum,
    ) -> Result<()> {
        const TRIANGLES_PER_TASK: usize = 64;
        let Some(material) = primitive.material else {
            return Ok(());
        };
        let material = &self.gltf.materials[material];
        let nits = Vec3::from(material.emissive) * material.emissive_strength;
        if nits == Vec3::ZERO {
            return Ok(());
        }
        let image = match material.emissive_texture {
            Some(texture) => self.find_decoded_image(texture.texture)?,
            None => None,
        };
        let image = image.and_then(|image| Some((image, texels_of(image)?)));
        let luminance = nits.dot(LUMINANCE_WEIGHTS);
        let sides = if material.double_sided { 2.0 } else { 1.0 };
        let measure = |corners: &[u32]| {
            let [a, b, c] = [0, 1, 2].map(|corner| &vertices[corners[corner] as usize]);
            let origin = Vec3::from(a.position);
            let normal = (Vec3::from(b.position) - origin).cross(Vec3::from(c.position) - origin);
            let area_m2 = 0.5 * normal.length() * sides;
            let emission = match image {
                None => EmissionSum {
                    nits_m2: nits,
                    squared_luminance_m2: luminance * luminance,
                },
                Some((image, texels)) => {
                    sample_triangle(image, texels, nits, [a, b, c].map(|v| Vec2::from(v.uv0)))
                }
            };
            EmissionSum {
                nits_m2: emission.nits_m2 * area_m2,
                squared_luminance_m2: emission.squared_luminance_m2 * area_m2,
            }
        };
        let tasks: Vec<&[u32]> = indices.chunks(TRIANGLES_PER_TASK * 3).collect();
        let measured = tasks
            .par_iter()
            .map(|task| task.chunks(3).map(measure).collect::<Vec<EmissionSum>>())
            .collect::<Vec<_>>();
        for triangle in measured.iter().flatten() {
            sum.nits_m2 += triangle.nits_m2;
            sum.squared_luminance_m2 += triangle.squared_luminance_m2;
        }
        Ok(())
    }

    /// How much of each triangle the alpha cutout leaves.
    fn drawn_shares(
        &self,
        primitive: &Primitive,
        vertices: &[RawVertex],
        indices: &[u32],
    ) -> Result<Vec<f32>> {
        let all = || vec![1.0; indices.len() / 3];
        let Some(material) = primitive.material else {
            return Ok(all());
        };
        let cutoff = self.materials[material].alpha_cutoff;
        let base_color = self.gltf.materials[material].base_color_texture;
        let (Some(cutoff), Some(base_color)) = (cutoff, base_color) else {
            return Ok(all());
        };
        let image = self.find_decoded_image(base_color.texture)?;
        let Some((image, texels)) = image.and_then(|image| Some((image, texels_of(image)?))) else {
            return Ok(all());
        };
        let share = |corners: &[u32]| {
            let uvs = [0, 1, 2].map(|corner| Vec2::from(vertices[corners[corner] as usize].uv0));
            let mut drawn = 0.0;
            let texel_share = visit_texels(image, texels, uvs, |texel| {
                drawn += if f32::from(texel[3]) >= cutoff * 255.0 {
                    1.0
                } else {
                    0.0
                };
            });
            drawn * texel_share
        };
        Ok(indices.chunks(3).map(share).collect())
    }

    fn append_primitive(&mut self, primitive: &Primitive, work: &mut MeshCookWork) -> Result<()> {
        let gltf = self.gltf;
        let Some((positions, index_accessor)) = find_triangle_accessors(gltf, primitive) else {
            return Ok(());
        };
        let vertex_count = positions.count;
        let indices = read_indices(gltf, index_accessor);
        if let Some(&last) = indices
            .iter()
            .max()
            .filter(|&&last| last as usize >= vertex_count)
        {
            bail!(
                "Mesh index out of vertex bounds: a triangle names vertex {last} of {vertex_count}"
            );
        }
        let (mut vertices, has_tangents) = read_vertices(gltf, primitive, vertex_count, &indices);
        if self.turned_to_engine_forward {
            for vertex in &mut vertices {
                let turn = |x: &mut f32, z: &mut f32| {
                    let turned = axes::turn_to_engine_forward(Vec3::new(*x, 0.0, *z));
                    (*x, *z) = (turned.x, turned.z);
                };
                let [x, _, z] = &mut vertex.position;
                turn(x, z);
                let [x, _, z] = &mut vertex.normal;
                turn(x, z);
                let [x, _, z, _] = &mut vertex.tangent;
                turn(x, z);
            }
        }
        let material_slot = self.add_material_slot(primitive, work)?;
        self.add_emission(primitive, &vertices, &indices, &mut work.emission)?;

        let mesh = &mut work.mesh;
        let first_vertex = mesh.vertices.len() as u32;
        mesh.submeshes.push(Submesh {
            first_index: mesh.indices.len() as u32,
            index_count: indices.len() as u32,
            material_slot,
            needs_tangents: !has_tangents,
        });
        mesh.indices
            .extend(indices.iter().map(|&index| first_vertex + index));
        let target_count = work.morph_target_count;
        let mut morph = read_morph(
            gltf,
            primitive,
            vertex_count,
            target_count,
            self.turned_to_engine_forward,
        );
        if mesh.vertex_flags & vertex_flag::HAS_SKINNING != 0 {
            let skin = work.skin.map(|skin| &self.skin_bindings[skin]);
            let skin_vertices = read_skin_vertices(gltf, primitive, vertex_count, skin);
            if let Some(skin) = skin.filter(|skin| !skin.joint_to_model.is_empty()) {
                let deltas = &mut morph.target_major_deltas;
                move_to_model_space(&skin.joint_to_model, &skin_vertices, &mut vertices, deltas);
            }
            let shares = self.drawn_shares(primitive, &vertices, &indices)?;
            append_body_points(
                &vertices,
                &skin_vertices,
                &indices,
                &shares,
                &mut self.body_points,
            );
            mesh.skin_vertices.extend(skin_vertices);
        }
        if mesh.vertex_flags & vertex_flag::HAS_EXTRA_STREAM != 0 {
            let has_colors = has_colors(&self.vrm, primitive);
            let mut extra_vertices = read_extra_vertices(gltf, primitive, vertex_count, has_colors);
            if self.is_iris(primitive) {
                measure_irises(&vertices, &indices, &mut extra_vertices);
            }
            mesh.extra_vertices.extend(extra_vertices);
        }
        mesh.vertices.extend(vertices);
        work.primitive_morphs.push(morph);
        Ok(())
    }
}
